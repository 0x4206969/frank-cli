#include "cli/browser.hpp"
#include "fh.hpp"
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincrypt.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <map>
#include <optional>

namespace fh::cli {
std::string form_encode(std::string_view value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') encoded.push_back(static_cast<char>(c));
        else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 15];
        }
    }
    return encoded;
}

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::string_view dynamic_client = "dynamic_agent_client";
using Bytes = std::array<BYTE, 32>;

std::string base64url(const Bytes& bytes) {
    char text[48]{};
    DWORD size = sizeof(text);
    if (!CryptBinaryToStringA(bytes.data(), static_cast<DWORD>(bytes.size()),
                              CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, text, &size))
        throw std::runtime_error("Unable to encode the sign-in challenge.");
    std::string encoded(text);
    while (encoded.ends_with('=')) encoded.pop_back();
    std::replace(encoded.begin(), encoded.end(), '+', '-');
    std::replace(encoded.begin(), encoded.end(), '/', '_');
    return encoded;
}

std::string random_value() {
    Bytes bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("Unable to generate a sign-in challenge.");
    return base64url(bytes);
}

void open_default_browser(const std::string& url) {
    const auto wide = widen(url);
    const auto init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW info{sizeof(info)};
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"open";
    info.lpFile = wide.c_str();
    info.nShow = SW_SHOWNORMAL;
    const auto opened = ShellExecuteExW(&info);
    if (SUCCEEDED(init)) CoUninitialize();
    if (!opened) throw std::runtime_error("Could not launch the default browser. Check your Windows HTTPS app.");
}

struct Winsock {
    Winsock() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("Winsock initialization failed.");
    }
    ~Winsock() { WSACleanup(); }
};

struct Socket {
    SOCKET value;
    explicit Socket(SOCKET s) : value(s) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};

std::string listen_local(SOCKET s) {
    const BOOL exclusive = TRUE;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(local);
    auto address = reinterpret_cast<sockaddr*>(&local);
    if (s == INVALID_SOCKET ||
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) ||
        bind(s, address, size) || getsockname(s, address, &size) || listen(s, SOMAXCONN))
        throw std::runtime_error("Could not open a loopback listener for sign-in.");
    return "127.0.0.1:" + std::to_string(ntohs(local.sin_port));
}

bool readable(SOCKET s, Clock::time_point deadline, std::stop_token stop) {
    while (Clock::now() < deadline) {
        if (stop.stop_requested()) throw Cancelled{};
        fd_set read{};
        FD_SET(s, &read);
        timeval timeout{0, 100000};
        int n = select(0, &read, nullptr, nullptr, &timeout);
        if (n == SOCKET_ERROR) throw std::runtime_error("The sign-in listener failed.");
        if (n > 0) return true;
    }
    return false;
}

std::optional<std::string> decode(std::string_view value) {
    std::string text;
    while (!value.empty()) {
        char c = value.front();
        value.remove_prefix(1);
        if (c == '+') c = ' ';
        else if (c == '%') {
            if (value.size() < 2) return {};
            unsigned int code{};
            auto end = value.data() + 2;
            auto [p, ec] = std::from_chars(value.data(), end, code, 16);
            if (ec != std::errc{} || p != end) return {};
            c = static_cast<char>(code);
            value.remove_prefix(2);
        }
        if (static_cast<unsigned char>(c) < 32 || c == 127) return {};
        text += c;
    }
    return text;
}

using Query = std::map<std::string, std::string>;

Query read_callback(SOCKET peer, const std::string& host, Clock::time_point deadline, std::stop_token stop) {
    std::string request;
    constexpr size_t limit = 16 * 1024;
    while (request.find("\r\n\r\n") == request.npos) {
        if (request.size() >= limit || !readable(peer, deadline, stop)) return {};
        char block[2048];
        int n = recv(peer, block, sizeof(block), 0);
        if (n <= 0) return {};
        request.append(block, n);
    }
    auto first = request.find("\r\n");
    std::string_view line(request.data(), first);
    constexpr std::string_view prefix = "GET /auth/callback?";
    if (!line.starts_with(prefix) || !line.ends_with(" HTTP/1.1")) return {};
    bool matched_host = false;
    for (size_t pos = first + 2;;) {
        auto end = request.find("\r\n", pos);
        if (pos == end || end == request.npos) break;
        std::string_view header(request.data() + pos, end - pos);
        if (header.size() >= 5 && !_strnicmp(header.data(), "Host:", 5)) {
            header.remove_prefix(5);
            while (!header.empty() && (header.front() == ' ' || header.front() == '\t')) header.remove_prefix(1);
            if (matched_host || header != host) return {};
            matched_host = true;
        }
        pos = end + 2;
    }
    if (!matched_host) return {};
    auto query = line.substr(prefix.size(), line.size() - prefix.size() - 9);
    Query params;
    while (!query.empty()) {
        const auto sep = query.find('&');
        auto pair = query.substr(0, sep);
        const auto equal = pair.find('=');
        if (equal == pair.npos) return {};
        auto key = decode(pair.substr(0, equal)), val = decode(pair.substr(equal + 1));
        if (!key || !val || !params.emplace(*key, *val).second) return {};
        if (sep == query.npos) break;
        query.remove_prefix(sep + 1);
    }
    return params;
}

void reply(SOCKET peer, bool accepted) {
    std::string response = accepted ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 400 Bad Request\r\n";
    response += "Connection: close\r\nContent-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\n"
                "Referrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'\r\n\r\n";
    response += accepted ? "frank received your sign-in response. Return to the terminal to check the result."
                         : "This sign-in response was not accepted. Return to the frank terminal.";
    send(peer, response.data(), static_cast<int>(response.size()), 0);
    shutdown(peer, SD_SEND);
}
} // namespace

std::string browser_detail::challenge(std::string_view verifier) {
    Bytes hash{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(const_cast<char*>(verifier.data())), static_cast<ULONG>(verifier.size()),
                   hash.data(), static_cast<ULONG>(hash.size())) < 0)
        throw std::runtime_error("Unable to create the PKCE challenge.");
    return base64url(hash);
}

Authorization browser_detail::authorize_with(std::string_view host_id, std::string_view saved_client_id,
                                              std::stop_token stop,
                                              const std::function<void(const std::string&)>& open) {
    if (stop.stop_requested()) throw Cancelled{};
    if (host_id.empty() || saved_client_id == dynamic_client)
        throw std::runtime_error("Invalid local ChatGPT registration.");
    Winsock network;
    Socket listener(WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT));
    const auto host = listen_local(listener.value);
    const auto state = random_value();
    Authorization auth{"", std::string(saved_client_id), random_value(), random_value(),
                       "http://" + host + "/auth/callback"};
    std::string url = "https://auth.openai.com/api/accounts/authorize?response_type=code";
    if (auth.client_id.empty()) url += "&client_id=dynamic_agent_client&agent_name_hint=frank";
    else url += "&client_id=" + form_encode(auth.client_id);
    url += "&ext_agent_host_id=" + form_encode(host_id) + "&redirect_uri=" + form_encode(auth.redirect_uri) +
           "&scope=" + form_encode("openid profile email offline_access resource.invoke chatgpt.tokens.use.direct") +
           "&resource=" + form_encode("https://api.openai.com/v1") +
           "&state=" + state + "&nonce=" + auth.nonce + "&code_challenge_method=S256&code_challenge=" +
           challenge(auth.verifier);
    open(url);

    const auto deadline = Clock::now() + 5min;
    while (readable(listener.value, deadline, stop)) {
        Socket peer(accept(listener.value, nullptr, nullptr));
        if (peer.value == INVALID_SOCKET) throw std::runtime_error("Cannot accept the browser sign-in callback.");
        auto args = read_callback(peer.value, host, std::min(deadline, Clock::now() + 2s), stop);
        if (args["state"] != state) {
            // Ignore unrelated traffic (including preconnects) without cancelling a valid pending login.
            reply(peer.value, false);
            continue;
        }
        if (args.contains("error")) {
            reply(peer.value, false);
            throw std::runtime_error(args["error"] == "access_denied" ? "ChatGPT sign-in was declined."
                                                                      : "ChatGPT sign-in failed. Try /login again.");
        }
        if (auth.client_id.empty()) auth.client_id = args["client_id"];
        if (auth.client_id.empty() || auth.client_id == dynamic_client ||
            (args.contains("client_id") && args["client_id"] != auth.client_id) || args["code"].empty()) {
            reply(peer.value, false);
            throw std::runtime_error("ChatGPT returned an invalid sign-in response for this registration.");
        }
        if (stop.stop_requested()) throw Cancelled{};
        auth.code = std::move(args["code"]);
        reply(peer.value, true);
        return auth;
    }
    throw std::runtime_error("ChatGPT sign-in timed out. Run /login to try again.");
}

Authorization authorize(std::string_view host_id, std::string_view saved_client_id, std::stop_token stop) {
    return browser_detail::authorize_with(host_id, saved_client_id, stop, open_default_browser);
}
} // namespace fh::cli
