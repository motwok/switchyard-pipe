// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/pipes.hpp"

#include "platform/posix/api.hpp"
#include "platform/posix/stream.hpp"

#include <sys/un.h>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <mutex>
#include <thread>

namespace swp::posix {

namespace {

bool sockaddr_for(const std::string& path, sockaddr_un& a)
{
    a = {};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path)
        return false;
    std::memcpy(a.sun_path, path.data(), path.size());
    return true;
}

template <class T> std::optional<T> number(const std::string& text)
{
    unsigned long v = 0;
    auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size())
        return std::nullopt;
    return static_cast<T>(v);
}

} // namespace

std::optional<Credentials> parse_credentials(const std::string& text)
{
    auto colon = text.find(':');
    auto uid = colon == std::string::npos ? std::nullopt : number<uid_t>(text.substr(0, colon));
    auto gid = colon == std::string::npos ? std::nullopt : number<gid_t>(text.substr(colon + 1));
    if (!uid || !gid)
        return std::nullopt;
    return Credentials{*uid, *gid};
}

bool may_impersonate(const std::string& user)
{
    auto c = parse_credentials(user);
    return c && (api().geteuid() == 0 || (c->uid == api().geteuid() && c->gid == api().getegid()));
}

std::optional<uid_t> find_user(const std::string& name)
{
    if (auto n = number<uid_t>(name))
        return n;
    auto* p = api().getpwnam(name.c_str());
    return p ? std::optional<uid_t>(p->pw_uid) : std::nullopt;
}

std::optional<gid_t> find_group(const std::string& name)
{
    if (auto n = number<gid_t>(name))
        return n;
    auto* g = api().getgrnam(name.c_str());
    return g ? std::optional<gid_t>(g->gr_gid) : std::nullopt;
}

int connect_unix(const std::string& path)
{
    sockaddr_un a{};
    int s = sockaddr_for(path, a) ? api().socket(AF_UNIX, SOCK_STREAM, 0) : -1;
    if (s >= 0 && api().connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(s);
        s = -1;
    }
    return s;
}

void UnixServer::stop()
{
    stop_accepting(*acceptor);
    ::unlink(path.c_str()); // PIPE-7
}

Expected<UnixServer> serve_unix(PosixLoop& loop, const std::string& path, mode_t mode, std::optional<uid_t> owner,
                                std::optional<gid_t> group, std::function<void(StreamPtr)> on_client)
{
    sockaddr_un a{};
    if (!sockaddr_for(path, a))
        return make_error("err_pipe_create", {path, error_text(ENAMETOOLONG)});
    struct stat st{};
    if (api().lstat(path.c_str(), &st) == 0) { // PIPE-2
        if (!S_ISSOCK(st.st_mode))
            return make_error("err_pipe_create", {path, error_text(EEXIST)});
        int probe = connect_unix(path);
        if (probe >= 0) {
            ::close(probe);
            return make_error("err_pipe_busy", {path});
        }
        ::unlink(path.c_str());
    }
    int s = api().socket(AF_UNIX, SOCK_STREAM, 0);
    int e = s < 0 ? errno : 0;
    bool bound = false;
    if (e == 0 && api().bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0)
        e = errno;
    else if (e == 0)
        bound = true;
    if (e == 0 && api().chmod(path.c_str(), mode) != 0) // PIPE-3
        e = errno;
    if (e == 0 && (owner || group) &&
        api().chown(path.c_str(), owner ? *owner : static_cast<uid_t>(-1), group ? *group : static_cast<gid_t>(-1)) !=
            0)
        e = errno;
    if (e == 0 && api().listen(s, SOMAXCONN) != 0)
        e = errno;
    if (e != 0) {
        if (s >= 0)
            ::close(s);
        if (bound)
            ::unlink(path.c_str());
        return make_error("err_pipe_create", {path, error_text(e)});
    }
    prepare_fd(s);
    return UnixServer{start_accepting(loop, s, false, std::move(on_client)), path};
}

struct PosixPipes::Shared {
    std::mutex mutex;
    PosixLoop* loop = nullptr;
};

PosixPipes::PosixPipes(PosixLoop& loop) : loop_(loop), shared_(std::make_shared<Shared>())
{
    shared_->loop = &loop;
}

PosixPipes::~PosixPipes()
{
    close_all();
    std::lock_guard lock(shared_->mutex);
    shared_->loop = nullptr;
}

Status PosixPipes::prepare(const Section& section)
{
    if (section.impersonate_user.empty())
        return ok_status();
    auto c = parse_credentials(section.impersonate_user);
    if (!c) // checked by the configuration (K-08)
        return make_error("err_impersonation", {section.impersonate_user, error_text(EINVAL)});
    accounts_[section.pipe.path] = *c;
    return ok_status();
}

Status PosixPipes::serve(const Section& section, std::function<void(StreamPtr)> on_client)
{
    std::optional<uid_t> owner;
    std::optional<gid_t> group;
    if (!section.pipe_owner.empty() && !(owner = find_user(section.pipe_owner)))
        return make_error("err_pipe_owner", {section.pipe_owner});
    if (!section.pipe_group.empty() && !(group = find_group(section.pipe_group)))
        return make_error("err_pipe_owner", {section.pipe_group});
    auto server = serve_unix(loop_, section.pipe.path, static_cast<mode_t>(section.pipe_mode), owner, group,
                             std::move(on_client));
    if (!server)
        return server.error();
    servers_.push_back(*server);
    return ok_status();
}

void PosixPipes::open(const Section& section, Millis, std::function<void(StreamPtr)> done)
{
    auto it = accounts_.find(section.pipe.path);
    auto account = it == accounts_.end() ? std::nullopt : std::optional<Credentials>(it->second);
    std::thread([shared = shared_, path = section.pipe.path, account, done] {
        int fd = -1;
        if (!account || api().become(account->uid, account->gid)) { // IMP-5
            fd = connect_unix(path);
            if (account)
                api().restore();
        }
        std::lock_guard lock(shared->mutex);
        if (!shared->loop) {
            if (fd >= 0)
                ::close(fd);
            return;
        }
        auto* loop = shared->loop;
        loop->post([loop, fd, done] {
            if (fd < 0)
                return done(nullptr);
            prepare_fd(fd);
            done(make_stream(*loop, fd));
        });
    }).detach();
}

void PosixPipes::close_all()
{
    for (auto& s : servers_)
        s.stop();
    servers_.clear();
}

} // namespace swp::posix
