// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/windows/pipes.hpp"

#include "platform/windows/stream.hpp"

#include <afunix.h>

#include <cstring>
#include <mutex>
#include <thread>

namespace swp::win {

namespace {

constexpr DWORD pipe_buffer = 65536;

std::shared_ptr<void> primary_group()
{
    HANDLE token = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token);
    UniqueHandle t(token);
    DWORD size = 0;
    GetTokenInformation(token, TokenPrimaryGroup, nullptr, 0, &size);
    std::vector<std::uint8_t> info(size);
    GetTokenInformation(token, TokenPrimaryGroup, info.data(), size, &size);
    auto* sid = reinterpret_cast<TOKEN_PRIMARY_GROUP*>(info.data())->PrimaryGroup;
    auto copy = std::shared_ptr<void>(::operator new(GetLengthSid(sid)), [](void* p) { ::operator delete(p); });
    CopySid(GetLengthSid(sid), copy.get(), sid);
    return copy;
}

std::wstring ace(DWORD mask, const std::wstring& sid)
{
    wchar_t text[16];
    swprintf(text, 16, L"0x%X", static_cast<unsigned>(mask));
    return L"(A;;" + std::wstring(text) + L";;;" + sid + L")";
}

DWORD access(unsigned bits)
{
    return (bits & 4 ? FILE_GENERIC_READ : 0) | (bits & 2 ? FILE_GENERIC_WRITE : 0);
}

bool sockaddr_for(const std::string& path, sockaddr_un& a)
{
    a = {};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path)
        return false;
    std::memcpy(a.sun_path, path.data(), path.size());
    return true;
}

HANDLE open_named(const std::wstring& path, bool message, Millis timeout)
{
    auto deadline = std::chrono::steady_clock::now() + timeout;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (;;) {
        h = api().CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) // PIPE-6
            break;
        auto left = std::chrono::duration_cast<Millis>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0)
            break;
        api().WaitNamedPipeW(path.c_str(), static_cast<DWORD>(left));
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (h != INVALID_HANDLE_VALUE && message && !api().SetNamedPipeHandleState(h, &mode, nullptr, nullptr)) {
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
    return h;
}

HANDLE open_unix(const std::string& path)
{
    sockaddr_un a{};
    SOCKET s = sockaddr_for(path, a) ? open_socket(AF_UNIX, 0) : INVALID_SOCKET;
    if (s != INVALID_SOCKET && ::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        closesocket(s);
        s = INVALID_SOCKET;
    }
    return s == INVALID_SOCKET ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(s);
}

void close_any(HANDLE h, bool socket)
{
    if (socket)
        closesocket(reinterpret_cast<SOCKET>(h));
    else
        CloseHandle(h);
}

} // namespace

Expected<std::wstring> pipe_sddl(unsigned mode, const std::string& owner, const std::string& group, bool named_pipe)
{
    auto self = process_sid();
    auto o = owner.empty() ? self : lookup_sid(owner);
    if (!o)
        return make_error("err_pipe_owner", {owner});
    auto g = group.empty() ? primary_group() : lookup_sid(group);
    if (!g)
        return make_error("err_pipe_owner", {group});
    std::wstring out;
    if (!owner.empty())
        out += L"O:" + sid_text(o.get());
    if (!group.empty())
        out += L"G:" + sid_text(g.get());
    out += L"D:P";
    if (named_pipe)
        out += L"(A;;FA;;;SY)(A;;FA;;;BA)" + ace(FILE_CREATE_PIPE_INSTANCE, sid_text(self.get()));
    else
        out += ace(DELETE, sid_text(self.get())); // PIPE-7
    struct Who {
        unsigned bits;
        std::wstring sid;
    };
    for (const auto& w : {Who{(mode >> 6) & 7, sid_text(o.get())}, Who{(mode >> 3) & 7, sid_text(g.get())},
                          Who{mode & 7, std::wstring(L"WD")}})
        if (access(w.bits))
            out += ace(access(w.bits), w.sid);
    return out;
}

class PipeServer : public std::enable_shared_from_this<PipeServer> {
public:
    PipeServer(IocpLoop& loop, std::wstring path, LocalPtr<void> sd, bool message,
               std::function<void(StreamPtr)> on_client)
        : loop_(loop), path_(std::move(path)), sd_(std::move(sd)), message_(message), on_client_(std::move(on_client))
    {
    }

    // A new waiting instance (PIPE-4).
    DWORD create()
    {
        SECURITY_ATTRIBUTES sa{sizeof sa, sd_.get(), FALSE};
        DWORD type = message_ ? PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE : PIPE_TYPE_BYTE | PIPE_READMODE_BYTE;
        waiting_ = api().CreateNamedPipeW(
            path_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first_ ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            type | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, pipe_buffer, pipe_buffer, 0, &sa);
        if (waiting_ == INVALID_HANDLE_VALUE)
            return GetLastError();
        first_ = false;
        if (auto st = loop_.associate(waiting_); !st) {
            CloseHandle(std::exchange(waiting_, INVALID_HANDLE_VALUE));
            return ERROR_INVALID_HANDLE;
        }
        auto self = shared_from_this();
        op_.done = [self](DWORD, DWORD e) { self->connected(e); };
        if (!api().ConnectNamedPipe(waiting_, op_.start(waiting_)) && GetLastError() != ERROR_IO_PENDING)
            loop_.fail(op_, GetLastError()); // ERROR_PIPE_CONNECTED: a client came first
        return 0;
    }

    void stop()
    {
        stopped_ = true;
        if (waiting_ != INVALID_HANDLE_VALUE)
            CloseHandle(std::exchange(waiting_, INVALID_HANDLE_VALUE));
    }

private:
    void connected(DWORD e)
    {
        if (stopped_)
            return;
        HANDLE h = std::exchange(waiting_, INVALID_HANDLE_VALUE);
        if (e == 0 || e == ERROR_PIPE_CONNECTED)
            on_client_(make_stream(loop_, h, message_ ? HandleKind::message_pipe : HandleKind::pipe));
        else
            CloseHandle(h);
        if (!stopped_)
            retry();
    }

    void retry()
    {
        if (create() == 0)
            return;
        std::weak_ptr<PipeServer> weak = shared_from_this();
        loop_.add_timer(Millis(100), [weak] {
            if (auto self = weak.lock(); self && !self->stopped_)
                self->retry();
        });
    }

    IocpLoop& loop_;
    std::wstring path_;
    LocalPtr<void> sd_;
    bool message_;
    std::function<void(StreamPtr)> on_client_;
    HANDLE waiting_ = INVALID_HANDLE_VALUE;
    IoOp op_;
    bool first_ = true;
    bool stopped_ = false;
};

Expected<std::shared_ptr<PipeServer>> serve_named_pipe(IocpLoop& loop, const std::string& path,
                                                       const std::wstring& sddl, bool message,
                                                       std::function<void(StreamPtr)> on_client)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
        return make_error("err_pipe_create", {path, error_text(GetLastError())});
    auto server = std::make_shared<PipeServer>(loop, wide(path), LocalPtr<void>(sd), message, std::move(on_client));
    auto e = server->create();
    if (e == ERROR_ACCESS_DENIED || e == ERROR_PIPE_BUSY) // FILE_FLAG_FIRST_PIPE_INSTANCE (PIPE-2)
        return make_error("err_pipe_busy", {path});
    if (e != 0)
        return make_error("err_pipe_create", {path, error_text(e)});
    return server;
}

void stop_pipe_server(PipeServer& server)
{
    server.stop();
}

Expected<std::shared_ptr<void>> logon_token(const std::string& user)
{
    auto sid = lookup_sid(user);
    if (!sid)
        return make_error("err_impersonation", {user, error_text(ERROR_NONE_MAPPED)});
    if (EqualSid(sid.get(), process_sid().get()))
        return std::shared_ptr<void>{};
    wchar_t name[256], domain[256], computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = 256, d = 256, c = MAX_COMPUTERNAME_LENGTH + 1;
    SID_NAME_USE use{};
    GetComputerNameW(computer, &c);
    if (!api().LookupAccountSidW(nullptr, sid.get(), name, &n, domain, &d, &use))
        return make_error("err_impersonation", {user, error_text(GetLastError())});
    HANDLE lsa = nullptr;
    NTSTATUS st = api().LsaConnectUntrusted(&lsa);
    if (st != 0)
        return make_error("err_impersonation", {user, error_text(LsaNtStatusToWinError(st))});
    bool local = _wcsicmp(domain, computer) == 0;
    char package_name[] = MSV1_0_PACKAGE_NAME;
    char kerberos[] = MICROSOFT_KERBEROS_NAME_A;
    char* chosen = local ? package_name : kerberos;
    LSA_STRING package{static_cast<USHORT>(std::strlen(chosen)), static_cast<USHORT>(std::strlen(chosen) + 1), chosen};
    ULONG package_id = 0;
    st = api().LsaLookupAuthenticationPackage(lsa, &package, &package_id);
    // MSV1_0_S4U_LOGON and KERB_S4U_LOGON have the same layout and message type 12.
    std::size_t nb = wcslen(name) * sizeof(wchar_t), db = wcslen(domain) * sizeof(wchar_t);
    std::vector<std::uint8_t> buffer(sizeof(KERB_S4U_LOGON) + nb + db);
    auto* logon = reinterpret_cast<KERB_S4U_LOGON*>(buffer.data());
    logon->MessageType = KerbS4ULogon;
    auto* strings = reinterpret_cast<wchar_t*>(buffer.data() + sizeof(KERB_S4U_LOGON));
    std::memcpy(strings, name, nb);
    std::memcpy(reinterpret_cast<std::uint8_t*>(strings) + nb, domain, db);
    logon->ClientUpn = {static_cast<USHORT>(nb), static_cast<USHORT>(nb), strings};
    logon->ClientRealm = {static_cast<USHORT>(db), static_cast<USHORT>(db),
                          reinterpret_cast<wchar_t*>(reinterpret_cast<std::uint8_t*>(strings) + nb)};
    TOKEN_SOURCE source{};
    std::memcpy(source.SourceName, "swpipe", 6);
    AllocateLocallyUniqueId(&source.SourceIdentifier);
    char origin_name[] = "switchyard-pipe";
    LSA_STRING origin{15, 16, origin_name};
    void* profile = nullptr;
    ULONG profile_size = 0;
    LUID luid{};
    HANDLE token = nullptr;
    QUOTA_LIMITS quotas{};
    NTSTATUS sub = 0;
    if (st == 0)
        st = api().LsaLogonUser(lsa, &origin, ::Network, package_id, buffer.data(), static_cast<ULONG>(buffer.size()),
                                nullptr, &source, &profile, &profile_size, &luid, &token, &quotas, &sub);
    LsaDeregisterLogonProcess(lsa);
    if (st != 0)
        return make_error("err_impersonation", {user, error_text(LsaNtStatusToWinError(st))});
    LsaFreeReturnBuffer(profile);
    return std::shared_ptr<void>(token, [](void* h) { CloseHandle(h); });
}

bool may_impersonate(const std::string& user)
{
    auto sid = lookup_sid(user);
    if (!sid)
        return false;
    auto self = process_sid();
    if (EqualSid(sid.get(), self.get()) || IsWellKnownSid(self.get(), WinLocalSystemSid))
        return true;
    HANDLE token = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token);
    UniqueHandle t(token);
    DWORD size = 0;
    api().GetTokenInformation(token, TokenPrivileges, nullptr, 0, &size);
    std::vector<std::uint8_t> info(size);
    api().GetTokenInformation(token, TokenPrivileges, info.data(), size, &size);
    LUID tcb{};
    LookupPrivilegeValueW(nullptr, SE_TCB_NAME, &tcb);
    auto* p = reinterpret_cast<TOKEN_PRIVILEGES*>(info.data());
    for (DWORD i = 0; i < p->PrivilegeCount; ++i)
        if (p->Privileges[i].Luid.LowPart == tcb.LowPart && p->Privileges[i].Luid.HighPart == tcb.HighPart)
            return true;
    return false;
}

struct WinPipes::Shared {
    std::mutex mutex;
    IocpLoop* loop = nullptr;
};

WinPipes::WinPipes(IocpLoop& loop) : loop_(loop), shared_(std::make_shared<Shared>())
{
    init_winsock();
    shared_->loop = &loop;
}

WinPipes::~WinPipes()
{
    close_all();
    std::lock_guard lock(shared_->mutex);
    shared_->loop = nullptr;
}

Status WinPipes::prepare(const Section& section)
{
    if (section.impersonate_user.empty())
        return ok_status();
    auto token = logon_token(section.impersonate_user); // IMP-4
    if (!token)
        return token.error();
    tokens_[section.pipe.path] = *token;
    return ok_status();
}

Status WinPipes::serve(const Section& section, std::function<void(StreamPtr)> on_client)
{
    const auto& path = section.pipe.path;
    auto sddl = pipe_sddl(section.pipe_mode, section.pipe_owner, section.pipe_group, section.pipe.named_pipe);
    if (!sddl)
        return sddl.error();
    if (section.pipe.named_pipe) {
        auto server = serve_named_pipe(loop_, path, *sddl, section.mode == PipeMode::datagram, std::move(on_client));
        if (!server)
            return server.error();
        servers_.push_back(*server);
        return ok_status();
    }
    sockaddr_un a{};
    if (!sockaddr_for(path, a))
        return make_error("err_pipe_create", {path, error_text(ERROR_FILENAME_EXCED_RANGE)});
    auto wpath = wide(path);
    DWORD attributes = GetFileAttributesW(wpath.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) { // PIPE-2
        HANDLE probe = open_unix(path);
        if (probe != INVALID_HANDLE_VALUE) {
            closesocket(reinterpret_cast<SOCKET>(probe));
            return make_error("err_pipe_busy", {path});
        }
        if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return make_error("err_pipe_create", {path, error_text(ERROR_FILE_EXISTS)});
        DeleteFileW(wpath.c_str());
    }
    SOCKET s = open_socket(AF_UNIX, 0);
    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl->c_str(), SDDL_REVISION_1, &sd, nullptr);
    LocalPtr<void> owned(sd);
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    PSID owner = nullptr, group = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    GetSecurityDescriptorOwner(sd, &owner, &defaulted);
    GetSecurityDescriptorGroup(sd, &group, &defaulted);
    SECURITY_INFORMATION what = DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION |
                                (owner ? OWNER_SECURITY_INFORMATION : 0) | (group ? GROUP_SECURITY_INFORMATION : 0);
    DWORD e = 0;
    if (api().bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || api().listen(s, SOMAXCONN) != 0)
        e = static_cast<DWORD>(WSAGetLastError());
    else
        e = api().SetNamedSecurityInfoW(wpath.data(), SE_FILE_OBJECT, what, owner, group, dacl, nullptr); // PIPE-3
    if (e == 0 && !loop_.associate(reinterpret_cast<HANDLE>(s)))
        e = ERROR_INVALID_HANDLE;
    if (e != 0) {
        closesocket(s);
        DeleteFileW(wpath.c_str());
        return make_error("err_pipe_create", {path, error_text(e)});
    }
    files_.push_back(path);
    sockets_.push_back(start_accepting(loop_, s, AF_UNIX, std::move(on_client)));
    return ok_status();
}

void WinPipes::open(const Section& section, Millis timeout, std::function<void(StreamPtr)> done)
{
    auto it = tokens_.find(section.pipe.path);
    auto token = it == tokens_.end() ? nullptr : it->second;
    bool named = section.pipe.named_pipe;
    bool message = section.mode == PipeMode::datagram;
    std::thread([shared = shared_, path = section.pipe.path, named, message, token, timeout, done] {
        HANDLE h = INVALID_HANDLE_VALUE;
        if (!token || api().ImpersonateLoggedOnUser(token.get())) {
            h = named ? open_named(wide(path), message, timeout) : open_unix(path);
            if (token)
                RevertToSelf();
        }
        std::lock_guard lock(shared->mutex);
        if (!shared->loop) {
            if (h != INVALID_HANDLE_VALUE)
                close_any(h, !named);
            return;
        }
        auto* loop = shared->loop;
        loop->post([loop, h, named, message, done] {
            if (h == INVALID_HANDLE_VALUE)
                return done(nullptr);
            if (!loop->associate(h)) {
                close_any(h, !named);
                return done(nullptr);
            }
            auto kind = !named ? HandleKind::socket : message ? HandleKind::message_pipe : HandleKind::pipe;
            done(make_stream(*loop, h, kind));
        });
    }).detach();
}

void WinPipes::close_all()
{
    for (const auto& s : servers_)
        s->stop();
    for (const auto& s : sockets_)
        stop_accepting(*s);
    for (const auto& f : files_) // PIPE-7
        DeleteFileW(wide(f).c_str());
    servers_.clear();
    sockets_.clear();
    files_.clear();
}

Expected<std::string> read_status_pipe(const std::string& path)
{
    auto wpath = wide(path);
    HANDLE h = api().CreateFileW(wpath.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY && api().WaitNamedPipeW(wpath.c_str(), 2000))
        h = api().CreateFileW(wpath.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return system_error("CreateFile", GetLastError());
    UniqueHandle owned(h);
    std::string out;
    char buffer[4096];
    DWORD n = 0;
    while (api().ReadFile(h, buffer, sizeof buffer, &n, nullptr) && n > 0)
        out.append(buffer, n);
    return out;
}

} // namespace swp::win
