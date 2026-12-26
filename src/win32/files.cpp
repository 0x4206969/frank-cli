#include "win32/files.hpp"
#include <windows.h>
#include <objbase.h>
#include <bcrypt.h>
#include <sddl.h>
#include <algorithm>
#include <chrono>
#include <limits>
#include <system_error>

namespace fh {
namespace {
struct File {
    HANDLE value;
    File(const File&) = delete;
    explicit File(HANDLE h) : value(h) {}
    ~File() { close(); }
    void close() {
        if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = INVALID_HANDLE_VALUE;
    }
};

[[noreturn]] void fail(const fs::path& path, DWORD code = GetLastError()) {
    throw std::system_error(static_cast<int>(code), std::system_category(), utf8(path));
}

void write_all(HANDLE file, std::string_view data, const fs::path& path) {
    while (!data.empty()) {
        DWORD n = 0;
        auto chunk = static_cast<DWORD>(std::min<size_t>(data.size(), 1u << 20));
        if (!WriteFile(file, data.data(), chunk, &n, nullptr) || !n) fail(path);
        data.remove_prefix(n);
    }
}

void check_handle(HANDLE file, const fs::path& path) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (file == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file, &info)) fail(path);
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        GetFileType(file) != FILE_TYPE_DISK)
        throw std::runtime_error("Expected a regular file at " + utf8(path));
}
} // namespace

std::wstring widen(std::string_view text) {
    if (text.empty()) return {};
    if (text.size() > INT_MAX) throw std::length_error("Text too long");
    int n = static_cast<int>(text.size());
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), n, nullptr, 0);
    if (!size) throw std::runtime_error("Invalid UTF-8 input");
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), n, result.data(), size);
    return result;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    if (text.size() > INT_MAX) throw std::length_error("Text too long");
    int n = static_cast<int>(text.size());
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), n, nullptr, 0, nullptr, nullptr);
    if (!size) throw std::runtime_error("Invalid UTF-16 input");
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), n, result.data(), size, nullptr, nullptr);
    return result;
}

std::string utf8(const fs::path& path) { return narrow(path.generic_wstring()); }

std::string digest(std::string_view bytes) {
    unsigned char hash[32];
    if (bytes.size() > std::numeric_limits<ULONG>::max() ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                   static_cast<ULONG>(bytes.size()), hash, sizeof(hash)) < 0)
        throw std::runtime_error("Cannot compute content digest");
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (auto v : hash) {
        hex += digits[v >> 4];
        hex += digits[v & 15];
    }
    return hex;
}

std::string unique_id() {
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) throw std::runtime_error("Could not allocate an ID");
    wchar_t buffer[40]{};
    StringFromGUID2(id, buffer, 40);
    std::string result;
    for (wchar_t c : buffer) {
        if (c >= L'A' && c <= L'F') result += static_cast<char>(c - L'A' + 'a');
        if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f')) result += static_cast<char>(c);
    }
    return result;
}

int64_t unix_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

fs::path local_path(const fs::path& path) {
    const auto full = fs::absolute(path).lexically_normal();
    auto root = full.root_path().wstring();
    if (root.size() != 3 || root[1] != L':' || GetDriveTypeW(root.c_str()) != DRIVE_FIXED)
        throw std::runtime_error("Select a local directory on a fixed drive");
    return full;
}

fs::path extended_local_path(const fs::path& path) {
    // The Win32 extended prefix disables normal slash and dot resolution.
    auto full = local_path(path);
    return LR"(\\?\)" + full.make_preferred().native();
}

void ensure_dir(const fs::path& dir) {
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) fail(dir);
    auto attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !(attr & FILE_ATTRIBUTE_DIRECTORY))
        throw std::runtime_error("Expected a local directory without a junction at " + utf8(dir));
}

void private_home(const fs::path& home) {
    if (home == home.root_path()) throw std::runtime_error("Use a dedicated application data directory");
    fs::create_directories(home.parent_path());
    if (!fs::exists(home)) {
        // Set the DACL at creation, before writing any user content.
        HANDLE token{};
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) fail(home);
        File owner(token);
        DWORD bytes = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
        std::vector<unsigned char> data(bytes);
        if (!GetTokenInformation(token, TokenUser, data.data(), bytes, &bytes)) fail(home);
        LPWSTR sid = nullptr;
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &sid)) fail(home);
        const std::wstring descriptor = std::wstring(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;") + sid + L")";
        LocalFree(sid);
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(descriptor.c_str(), SDDL_REVISION_1, &sd, nullptr))
            fail(home);
        SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
        BOOL created = CreateDirectoryW(home.c_str(), &sa);
        auto error = GetLastError();
        LocalFree(sd);
        if (!created && error != ERROR_ALREADY_EXISTS) fail(home, error);
    }
    ensure_dir(home);
    ensure_dir(home / "sessions");
    ensure_dir(home / "locks");
}

std::string read_file(const fs::path& path) {
    File file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    check_handle(file.value, path);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size)) fail(path);
    if (size.QuadPart > 256ll * 1024 * 1024) throw std::runtime_error("Session file exceeds 256 MiB");
    std::string result(static_cast<size_t>(size.QuadPart), '\0');
    DWORD n = 0;
    if (!ReadFile(file.value, result.data(), static_cast<DWORD>(result.size()), &n, nullptr)) fail(path);
    if (n != result.size()) throw std::runtime_error("File changed during read: " + utf8(path));
    return result;
}

void atomic_write(const fs::path& path, std::string_view data, bool create_only) {
    const auto tmp = path.parent_path() / (unique_id() + ".tmp");
    File file(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.value == INVALID_HANDLE_VALUE) fail(tmp);
    try {
        write_all(file.value, data, tmp);
        if (!FlushFileBuffers(file.value)) fail(tmp);
        file.close();
        for (int attempt = 0;; ++attempt) {
            auto attr = GetFileAttributesW(path.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES) {
                if (GetLastError() != ERROR_FILE_NOT_FOUND) fail(path);
                if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) return;
            } else {
                if (create_only) throw std::runtime_error("File already exists: " + utf8(path));
                if (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
                    throw std::runtime_error("Unsafe session file: " + utf8(path));
                if (ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, 0, nullptr, nullptr)) return;
            }
            auto error = GetLastError();
            if (attempt == 4 || error != ERROR_SHARING_VIOLATION) fail(path, error);
            Sleep(15u << attempt);
        }
    } catch (...) {
        file.close();
        DeleteFileW(tmp.c_str());
        throw;
    }
}

void append_log(const fs::path& path, const Json& event) {
    File file(CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
                          nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    check_handle(file.value, path);
    write_all(file.value, event.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n", path);
}
} // namespace fh
