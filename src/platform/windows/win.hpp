// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <ntsecapi.h>
// clang-format on

#include "core/error.hpp"

#include <functional>
#include <memory>
#include <string>

namespace swp::win {

// Windows functions used by the platform layer; tests replace entries to reach error paths.
struct Api {
    decltype(&::CreateIoCompletionPort) CreateIoCompletionPort = &::CreateIoCompletionPort;
    decltype(&::GetQueuedCompletionStatusEx) GetQueuedCompletionStatusEx = &::GetQueuedCompletionStatusEx;

    decltype(&::WSASocketW) WSASocketW = &::WSASocketW;
    decltype(&::bind) bind = &::bind;
    decltype(&::listen) listen = &::listen;
    decltype(&::WSARecv) WSARecv = &::WSARecv;
    decltype(&::WSASend) WSASend = &::WSASend;
    decltype(&::GetAddrInfoW) GetAddrInfoW = &::GetAddrInfoW;
    BOOL(PASCAL* AcceptEx)(SOCKET, SOCKET, PVOID, DWORD, DWORD, DWORD, LPDWORD, LPOVERLAPPED) = nullptr;
    BOOL(PASCAL* ConnectEx)(SOCKET, const sockaddr*, int, PVOID, DWORD, LPDWORD, LPOVERLAPPED) = nullptr;

    decltype(&::CreateNamedPipeW) CreateNamedPipeW = &::CreateNamedPipeW;
    decltype(&::ConnectNamedPipe) ConnectNamedPipe = &::ConnectNamedPipe;
    decltype(&::CreateFileW) CreateFileW = &::CreateFileW;
    decltype(&::WaitNamedPipeW) WaitNamedPipeW = &::WaitNamedPipeW;
    decltype(&::SetNamedPipeHandleState) SetNamedPipeHandleState = &::SetNamedPipeHandleState;
    decltype(&::ReadFile) ReadFile = &::ReadFile;
    decltype(&::WriteFile) WriteFile = &::WriteFile;

    decltype(&::GetNamedSecurityInfoW) GetNamedSecurityInfoW = &::GetNamedSecurityInfoW;
    decltype(&::SetNamedSecurityInfoW) SetNamedSecurityInfoW = &::SetNamedSecurityInfoW;
    decltype(&::LookupAccountNameW) LookupAccountNameW = &::LookupAccountNameW;
    decltype(&::LookupAccountSidW) LookupAccountSidW = &::LookupAccountSidW;
    decltype(&::OpenProcessToken) OpenProcessToken = &::OpenProcessToken;
    decltype(&::GetTokenInformation) GetTokenInformation = &::GetTokenInformation;
    decltype(&::LsaConnectUntrusted) LsaConnectUntrusted = &::LsaConnectUntrusted;
    decltype(&::LsaLookupAuthenticationPackage) LsaLookupAuthenticationPackage = &::LsaLookupAuthenticationPackage;
    decltype(&::LsaLogonUser) LsaLogonUser = &::LsaLogonUser;
    decltype(&::ImpersonateLoggedOnUser) ImpersonateLoggedOnUser = &::ImpersonateLoggedOnUser;

    decltype(&::OpenSCManagerW) OpenSCManagerW = &::OpenSCManagerW;
    decltype(&::CreateServiceW) CreateServiceW = &::CreateServiceW;
    decltype(&::OpenServiceW) OpenServiceW = &::OpenServiceW;
    decltype(&::ChangeServiceConfig2W) ChangeServiceConfig2W = &::ChangeServiceConfig2W;
    decltype(&::StartServiceW) StartServiceW = &::StartServiceW;
    decltype(&::ControlService) ControlService = &::ControlService;
    decltype(&::QueryServiceStatus) QueryServiceStatus = &::QueryServiceStatus;
    decltype(&::DeleteService) DeleteService = &::DeleteService;
    decltype(&::CloseServiceHandle) CloseServiceHandle = &::CloseServiceHandle;
    decltype(&::StartServiceCtrlDispatcherW) StartServiceCtrlDispatcherW = &::StartServiceCtrlDispatcherW;
    decltype(&::RegisterServiceCtrlHandlerExW) RegisterServiceCtrlHandlerExW = &::RegisterServiceCtrlHandlerExW;
    decltype(&::SetServiceStatus) SetServiceStatus = &::SetServiceStatus;
    decltype(&::RegisterEventSourceW) RegisterEventSourceW = &::RegisterEventSourceW;
    decltype(&::ReportEventW) ReportEventW = &::ReportEventW;
    decltype(&::DeregisterEventSource) DeregisterEventSource = &::DeregisterEventSource;
    decltype(&::GetConsoleMode) GetConsoleMode = &::GetConsoleMode;
    decltype(&::WriteConsoleW) WriteConsoleW = &::WriteConsoleW;
    decltype(&::SetConsoleCtrlHandler) SetConsoleCtrlHandler = &::SetConsoleCtrlHandler;
    decltype(&::Sleep) Sleep = &::Sleep;
};

Api& api();

std::wstring wide(const std::string& utf8);
std::string utf8(const std::wstring& text);
std::string error_text(DWORD error);
// err_system with the name of the call and the text of the error.
Error system_error(const char* call, DWORD error);

// WSAStartup and the extension functions, once per process.
void init_winsock();

struct HandleCloser {
    void operator()(HANDLE h) const
    {
        if (h && h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

struct LocalFreer {
    void operator()(void* p) const { LocalFree(p); }
};
template <class T> using LocalPtr = std::unique_ptr<T, LocalFreer>;

// "S-1-..." of a SID.
std::wstring sid_text(void* sid);
// SID of the process account (P-01, CFG-9).
std::shared_ptr<void> process_sid();
// "S-1-..." or account name to SID; nullptr if unknown.
std::shared_ptr<void> lookup_sid(const std::string& account);

} // namespace swp::win
