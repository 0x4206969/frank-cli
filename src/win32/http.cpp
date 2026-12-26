#include "win32/http.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <mutex>

namespace fh::http {
namespace {

struct Close {
    void operator()(HINTERNET h) const noexcept { WinHttpCloseHandle(h); }
};
using Handle = std::unique_ptr<void, Close>;

[[noreturn]] void fail(DWORD code = GetLastError()) {
    const auto message = "WinHTTP error " + std::to_string(code);
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT:
        case ERROR_WINHTTP_CANNOT_CONNECT:
        case ERROR_WINHTTP_CONNECTION_ERROR:
        case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        case ERROR_WINHTTP_RESEND_REQUEST:
            throw TransientError(message);
        case ERROR_WINHTTP_SECURE_FAILURE:
            throw ProviderError("error", message + " (TLS validation failed)");
        default:
            throw ProviderError("error", message);
    }
}

// One worker issues one operation at a time. WinHTTP callbacks only publish its
// completion. In particular, closing a pending request never races an API call.
class Request {
    Handle h_;
    std::mutex mutex_;
    std::condition_variable_any cv_;
    DWORD status_{}, error_{}, count_{};
    bool closed_{};

    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD event, void* data, DWORD size) noexcept {
        if (!context) return;
        auto& self = *reinterpret_cast<Request*>(context);
        std::lock_guard lock(self.mutex_);
        if (event == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING)
            self.closed_ = true;
        else {
            self.status_ = event;
            self.count_ = event == WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE ? *static_cast<DWORD*>(data) : size;
            if (event == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR)
                self.error_ = static_cast<WINHTTP_ASYNC_RESULT*>(data)->dwError;
        }
        self.cv_.notify_one();
    }

public:
    Request(HINTERNET connection, const std::wstring& path, bool tls, bool get_json)
        : h_(WinHttpOpenRequest(connection, get_json ? L"GET" : L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                WINHTTP_DEFAULT_ACCEPT_TYPES, tls ? WINHTTP_FLAG_SECURE : 0)) {
        if (!h_) fail();
        DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
        if (!WinHttpSetOption(get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) fail();
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(this);
        if (!WinHttpSetOption(get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) fail();
        constexpr DWORD flags = WINHTTP_CALLBACK_FLAG_HANDLES | WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE |
                                WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE |
                                WINHTTP_CALLBACK_FLAG_REQUEST_ERROR | WINHTTP_CALLBACK_FLAG_DATA_AVAILABLE;
        if (WinHttpSetStatusCallback(get(), callback, flags, 0) == WINHTTP_INVALID_STATUS_CALLBACK) fail();
    }

    ~Request() {
        // HANDLE_CLOSING is the final callback, possibly after WinHttpCloseHandle returns.
        h_.reset();
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&]{ return closed_; });
    }

    HINTERNET get() const { return h_.get(); }

    DWORD wait(BOOL started, DWORD expected, std::stop_token stop) {
        if (!started) fail();
        std::unique_lock lock(mutex_);
        cv_.wait(lock, stop, [&]{ return status_ != 0; });
        if (stop.stop_requested()) throw Cancelled{};
        if (error_) fail(error_);
        if (std::exchange(status_, 0) != expected)
            throw ProviderError("error", "Unexpected WinHTTP completion");
        return count_;
    }
};

Reply query_headers(HINTERNET request) {
    DWORD code{}, size = sizeof(code);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                             &code, &size, nullptr)) fail();
    Reply head{code};
    wchar_t mime[256]{};
    size = sizeof(mime);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE, nullptr, mime, &size, nullptr))
        head.json = _wcsnicmp(mime, L"application/json", 16) == 0;
    if (code >= 400) {
        // WinHTTP's numeric query can fail for Retry-After. Read the actual header:
        // like FreeHand providers._retry_after, accept seconds (including fractional)
        // or an HTTP date. Distinguish an explicit zero from no server advice.
        wchar_t raw[128]{};
        size = sizeof(raw);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Retry-After", raw, &size, nullptr)) {
            auto value = narrow(raw);
            double seconds{};
            auto [end, error] = std::from_chars(value.data(), value.data()+value.size(), seconds);
            SYSTEMTIME retry{};
            FILETIME then{}, now{};
            if (error == std::errc{} && end == value.data()+value.size() && std::isfinite(seconds)) {
                head.retry_after_ms = static_cast<unsigned>(std::ceil(std::clamp(seconds, 0.0, 86400.0) * 1000));
            } else if (WinHttpTimeToSystemTime(raw, &retry) && SystemTimeToFileTime(&retry, &then)) {
                GetSystemTimeAsFileTime(&now);
                auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) + t.dwLowDateTime; };
                const auto left = ticks(then) > ticks(now) ? ticks(then) - ticks(now) : 0;
                head.retry_after_ms = static_cast<unsigned>(std::min<uint64_t>(86400000, (left + 9999) / 10000));
            }
        }
    }
    return head;
}

} // namespace

struct Client::Impl {
    Handle session, connection;
    std::wstring path, headers;
    bool tls{}, get_json{}, mcp{}, responses{};
};

Client::Client(std::string api_base, std::string api_key, Operation op) : impl_(std::make_unique<Impl>()) {
    auto& client = *impl_;
    if (api_base.empty() || api_base.size() > 4096 ||
        api_base.find_first_of("\\?#@") != std::string::npos ||
        std::any_of(api_base.begin(), api_base.end(), [](unsigned char ch){ return ch <= 32 || ch == 127; }))
        throw ProviderError("error", "Invalid API base URL");
    client.mcp = op == Operation::mcp;
    client.responses = op == Operation::responses;
    while (!client.mcp && api_base.ends_with('/')) api_base.pop_back();
    bool model = op == Operation::responses || op == Operation::messages || op == Operation::chat;
    auto url = widen(api_base + (op == Operation::responses ? "/responses" : op == Operation::messages ?
        "/messages" : op == Operation::chat ? "/chat/completions" : ""));
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = DWORD(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, ICU_REJECT_USERPWD, &parts) ||
        !parts.dwHostNameLength || !parts.dwUrlPathLength || !parts.nPort)
        throw ProviderError("error", "Invalid API base URL");
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    client.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    client.tls = parts.nScheme == INTERNET_SCHEME_HTTPS;
    bool loopback = host == L"127.0.0.1" || host == L"[::1]" || host == L"::1";
    if (!client.tls && !(loopback && parts.nScheme == INTERNET_SCHEME_HTTP))
        throw ProviderError("error", "Plain HTTP is allowed only on 127.0.0.1 or [::1]");
    if (!client.tls && !model && !client.mcp)
        throw ProviderError("error", "Authentication requires HTTPS.");
    client.get_json = op == Operation::get_json;
    if (client.get_json) client.headers = L"Accept: application/json\r\n";
    else if (op == Operation::post_form)
        client.headers = L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n";
    else if (model && op != Operation::responses) client.headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
    else client.headers = L"Content-Type: application/json\r\nAccept: text/event-stream, application/json\r\n";
    if (op == Operation::messages) client.headers += L"anthropic-version: 2023-06-01\r\n";
    if (client.tls && !api_key.empty()) {
        if (std::any_of(api_key.begin(), api_key.end(), [](unsigned char ch){ return ch <= 32 || ch >= 127; }))
            throw ProviderError("error", "Invalid API key format");
        client.headers += (op == Operation::messages ? L"x-api-key: " : L"Authorization: Bearer ") + widen(api_key) + L"\r\n";
    }

    // Loopback tests and local models must not route through the user's web proxy.
    client.session.reset(WinHttpOpen(L"frank/" FRANK_VERSION, loopback ? WINHTTP_ACCESS_TYPE_NO_PROXY :
                                     WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    int timeout = model ? 300000 : 20000;
    if (!client.session || !WinHttpSetTimeouts(client.session.get(), 15000, 15000, 30000, timeout)) fail();
    client.connection.reset(WinHttpConnect(client.session.get(), host.c_str(), parts.nPort, 0));
    if (!client.connection) fail();
}

Client::~Client() = default;

Reply Client::send(const std::string& body, std::stop_token stop, const Consumer& consume, const Json& headers) {
    if (stop.stop_requested()) throw Cancelled{};
    if (body.size() > MAXDWORD) throw ProviderError("error", "Provider request too large");
    auto& client = *impl_;
    // WinHTTP may still access the buffers while cancellation is completing.
    std::array<char, 16384> bytes;
    Request request(client.connection.get(), client.path, client.tls, client.get_json);
    const auto size = static_cast<DWORD>(body.size());
    // Microsoft Responses.send uses the cache key in UUID form for session
    // affinity. Keep this independent of MCP and never accept arbitrary headers.
    if (client.responses && headers.contains("session_id")) {
        const auto& id = headers.at("session_id").get_ref<const std::string&>();
        if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != id.npos)
            throw std::invalid_argument("Invalid Responses session ID.");
        auto header = widen("session_id: " + id.substr(0,8) + "-" + id.substr(8,4) + "-" + id.substr(12,4)
                            + "-" + id.substr(16,4) + "-" + id.substr(20) + "\r\n");
        if (!WinHttpAddRequestHeaders(request.get(),header.c_str(),DWORD(-1),WINHTTP_ADDREQ_FLAG_ADD)) fail();
    }
    std::wstring extra;
    if (client.mcp) {
        extra = client.headers;
        for (auto& [key, val] : headers.items()) {
            auto value = val.get<std::string>();
            if (key.empty() || key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != key.npos ||
                std::any_of(value.begin(), value.end(), [](unsigned char ch){ return ch < 32 || ch >= 127; }))
                throw std::invalid_argument("Invalid MCP header.");
            for (auto name : {"host", "connection", "transfer-encoding", "content-length", "content-type", "accept"})
                if (!_stricmp(key.c_str(), name)) throw std::invalid_argument("Reserved MCP header.");
            extra += widen(key + ": " + value + "\r\n");
        }
    }
    request.wait(WinHttpSendRequest(request.get(), client.mcp ? extra.c_str() : client.headers.c_str(), DWORD(-1),
                                    size ? const_cast<char*>(body.data()) : nullptr, size, size, reinterpret_cast<DWORD_PTR>(&request)),
                 WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, stop);
    request.wait(WinHttpReceiveResponse(request.get(), nullptr), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, stop);
    auto head = query_headers(request.get());
    if (client.mcp) {
        wchar_t raw[4096]{};
        DWORD length = sizeof(raw);
        if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CUSTOM, L"Mcp-Session-Id", raw, &length, nullptr))
            head.mcp_session = narrow(raw);
    }
    while (!stop.stop_requested()) {
        // Reading a fixed block directly can stall small SSE events until it fills.
        auto available = request.wait(WinHttpQueryDataAvailable(request.get(), nullptr),
                                      WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE, stop);
        if (!available) break;
        auto length = std::min(available, static_cast<DWORD>(bytes.size()));
        auto n = request.wait(WinHttpReadData(request.get(), bytes.data(), length, nullptr),
                              WINHTTP_CALLBACK_STATUS_READ_COMPLETE, stop);
        if (!n || consume(head, std::string_view(bytes.data(), n))) break;
    }
    if (stop.stop_requested()) throw Cancelled{};
    return head;
}

} // namespace fh::http
