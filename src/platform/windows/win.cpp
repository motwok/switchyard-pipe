// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/windows/win.hpp"

#include <mutex>
#include <vector>

namespace swp::win {

Api& api()
{
    static Api a;
    return a;
}

std::wstring wide(const std::string& text)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string utf8(const std::wstring& text)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string error_text(DWORD error)
{
    wchar_t* buffer = nullptr;
    DWORD n =
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, error, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring text = n ? std::wstring(buffer, n) : L"error " + std::to_wstring(error);
    LocalFree(buffer);
    while (!text.empty() &&
           (text.back() == L'\n' || text.back() == L'\r' || text.back() == L' ' || text.back() == L'.'))
        text.pop_back();
    return utf8(text);
}

Error system_error(const char* call, DWORD error)
{
    return make_error("err_system", {call, error_text(error)});
}

void init_winsock()
{
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        DWORD n = 0;
        GUID accept = WSAID_ACCEPTEX;
        GUID connect = WSAID_CONNECTEX;
        decltype(api().AcceptEx) a = nullptr;
        decltype(api().ConnectEx) c = nullptr;
        WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &accept, sizeof accept, &a, sizeof a, &n, nullptr, nullptr);
        WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &connect, sizeof connect, &c, sizeof c, &n, nullptr, nullptr);
        closesocket(s);
        if (!api().AcceptEx)
            api().AcceptEx = a;
        if (!api().ConnectEx)
            api().ConnectEx = c;
    });
}

std::wstring sid_text(void* sid)
{
    wchar_t* text = nullptr;
    ConvertSidToStringSidW(sid, &text);
    LocalPtr<wchar_t> owned(text);
    return text;
}

std::shared_ptr<void> process_sid()
{
    HANDLE token = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token);
    UniqueHandle t(token);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<std::uint8_t> info(size);
    GetTokenInformation(token, TokenUser, info.data(), size, &size);
    auto* sid = reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid;
    auto copy = std::shared_ptr<void>(::operator new(GetLengthSid(sid)), [](void* p) { ::operator delete(p); });
    CopySid(GetLengthSid(sid), copy.get(), sid);
    return copy;
}

std::shared_ptr<void> lookup_sid(const std::string& account)
{
    PSID converted = nullptr;
    if (account.starts_with("S-1-") && ConvertStringSidToSidW(wide(account).c_str(), &converted)) {
        LocalPtr<void> owned(converted);
        auto copy =
            std::shared_ptr<void>(::operator new(GetLengthSid(converted)), [](void* p) { ::operator delete(p); });
        CopySid(GetLengthSid(converted), copy.get(), converted);
        return copy;
    }
    DWORD sid_size = SECURITY_MAX_SID_SIZE;
    auto sid = std::shared_ptr<void>(::operator new(sid_size), [](void* p) { ::operator delete(p); });
    wchar_t domain[256];
    DWORD domain_size = 256;
    SID_NAME_USE use{};
    if (!api().LookupAccountNameW(nullptr, wide(account).c_str(), sid.get(), &sid_size, domain, &domain_size, &use))
        return nullptr;
    return sid;
}

} // namespace swp::win
