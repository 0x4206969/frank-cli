#include "cli/secret.hpp"
#include <windows.h>
#include <dpapi.h>
#include <algorithm>
#include <array>

namespace fh::cli {
namespace {
struct Credential {
    const wchar_t* filename;
    std::string_view purpose;
};
// Bind each record to its purpose so an unrelated DPAPI blob cannot become a credential.
constexpr Credential api{L"openai.dpapi", "fhwin/openai-api-key/v1"};
constexpr Credential profile{L"chatgpt.dpapi", "fhwin/chatgpt-profile/v1"};
constexpr size_t max_length = 4096;

void validate(std::string_view key) {
    if (key.empty() || key.size() > max_length ||
        std::any_of(key.begin(), key.end(), [](unsigned char ch) {
            return ch <= 32 || ch >= 127 || ch == '"' || ch == '\'';
        }))
        throw std::runtime_error("Invalid API key format. Enter one key without spaces or quotes.");
}

struct HiddenInput {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode{};
    std::array<char, max_length> data{};

    HiddenInput() {
        if (!GetConsoleMode(input, &mode))
            throw std::runtime_error("Login requires a Windows terminal. Redirected key input is disabled.");
        // Receive Ctrl+C as an input event so the console is restored on cancellation.
        constexpr DWORD flags = ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT |
                                ENABLE_VIRTUAL_TERMINAL_INPUT;
        if (!SetConsoleMode(input, mode & ~flags))
            throw std::runtime_error("Cannot disable terminal echo. Login cancelled.");
    }

    ~HiddenInput() {
        SecureZeroMemory(data.data(), data.size());
        SetConsoleMode(input, mode);
    }
};

struct LocalBlob {
    DATA_BLOB blob{};
    ~LocalBlob() {
        if (blob.pbData) {
            SecureZeroMemory(blob.pbData, blob.cbData);
            LocalFree(blob.pbData);
        }
    }
    std::string_view bytes() const {
        return {reinterpret_cast<const char*>(blob.pbData), blob.cbData};
    }
};

DATA_BLOB view(std::string_view text) {
    return {static_cast<DWORD>(text.size()), reinterpret_cast<BYTE*>(const_cast<char*>(text.data()))};
}

bool present(const fs::path& home, Credential record) {
    const auto path = home / record.filename;
    auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
        throw std::runtime_error("Cannot inspect the saved credential.");
    }
    if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Expected a regular file for the saved credential.");
    return true;
}

void protect(const fs::path& home, Credential record, std::string_view text) {
    if (text.size() > 1024 * 1024) throw std::runtime_error("Credential is too large.");
    auto input = view(text);
    auto entropy = view(record.purpose);
    LocalBlob encrypted;
    if (!CryptProtectData(&input, L"fhwin", &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &encrypted.blob))
        throw std::runtime_error("Windows could not protect the credential for this user.");
    atomic_write(home / record.filename, encrypted.bytes());
}

void unprotect(const fs::path& home, Credential record, LocalBlob& plaintext) {
    const auto data = read_file(home / record.filename);
    auto encrypted = view(data);
    auto entropy = view(record.purpose);
    if (data.empty() || !CryptUnprotectData(&encrypted, nullptr, &entropy, nullptr, nullptr,
                                            CRYPTPROTECT_UI_FORBIDDEN, &plaintext.blob))
        throw std::runtime_error("Cannot unlock the saved credential. Use /login to replace it.");
}

void forget(const fs::path& home, Credential record) {
    if (!present(home, record)) return;
    const auto path = home / record.filename;
    if (!DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
        throw std::runtime_error("Cannot remove the saved credential.");
}
} // namespace

std::string read_secret(std::stop_token stop) {
    HiddenInput console;
    size_t length = 0;
    while (!stop.stop_requested()) {
        // Ctrl+Break can signal the host's stop token independently of the input queue.
        auto ready = WaitForSingleObject(console.input, stop.stop_possible() ? 100 : INFINITE);
        if (ready == WAIT_TIMEOUT) continue;
        if (ready != WAIT_OBJECT_0) throw std::runtime_error("Terminal input is unavailable.");
        INPUT_RECORD event{};
        DWORD count{};
        if (!ReadConsoleInputW(console.input, &event, 1, &count))
            throw std::runtime_error("Cannot read the API key from the terminal.");
        if (!count) return {};
        if (event.EventType != KEY_EVENT || !event.Event.KeyEvent.bKeyDown) continue;
        const auto& key = event.Event.KeyEvent;
        auto ch = key.uChar.UnicodeChar;
        if (ch == 3 || ch == 27 || key.wVirtualKeyCode == VK_ESCAPE) return {};
        if (ch == '\r' || ch == '\n' || key.wVirtualKeyCode == VK_RETURN) {
            if (!length) return {};
            if (length > max_length) throw std::runtime_error("The API key is too long.");
            std::string_view text(console.data.data(), length);
            validate(text);
            return std::string(text);
        }
        if (!ch) continue;
        for (auto n = key.wRepeatCount; n; --n) {
            if (ch == '\b') {
                if (length) --length;
            } else {
                // Consume even invalid pasted input until Enter so its tail never
                // becomes part of a task or an ordinary terminal command.
                if (length < max_length) console.data[length] = ch < 128 ? static_cast<char>(ch) : '\0';
                ++length;
            }
        }
    }
    return {};
}

bool has_secret(const fs::path& home) { return present(home, api); }
bool has_profile(const fs::path& home) { return present(home, profile); }
void forget_secret(const fs::path& home) { forget(home, api); }
void forget_profile(const fs::path& home) { forget(home, profile); }

void save_secret(const fs::path& home, const std::string& key) {
    validate(key);
    protect(home, api, key);
}

std::string load_secret(const fs::path& home) {
    if (!has_secret(home)) return {};
    LocalBlob plaintext;
    unprotect(home, api, plaintext);
    validate(plaintext.bytes());
    return std::string(plaintext.bytes());
}

void save_profile(const fs::path& home, const Json& value) {
    if (!value.is_object()) throw std::invalid_argument("Expected a sign-in profile.");
    struct Plaintext {
        std::string data;
        ~Plaintext() { SecureZeroMemory(data.data(), data.size()); }
    };
    Plaintext text{value.dump()};
    protect(home, profile, text.data);
}

Json load_profile(const fs::path& home) {
    if (!has_profile(home)) return Json::object();
    LocalBlob plaintext;
    unprotect(home, profile, plaintext);
    auto value = Json::parse(plaintext.bytes(), nullptr, false);
    if (!value.is_object()) throw std::runtime_error("Invalid sign-in profile. Use /login to replace it.");
    return value;
}
} // namespace fh::cli
