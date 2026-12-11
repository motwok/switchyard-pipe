// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/api.hpp"
#include "platform/posix/system.hpp"

#include <sys/syscall.h>
#include <sys/un.h>
#include <syslog.h>

#include <cctype>
#include <cstring>
#include <vector>

namespace swp::posix {

namespace {

thread_local bool changed = false;
thread_local gid_t saved_gid = 0;
thread_local std::vector<gid_t> saved_groups;

bool send_datagram(const std::string& path, std::string_view data)
{
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof a.sun_path)
        return false;
    std::memcpy(a.sun_path, path.data(), path.size());
    if (a.sun_path[0] == '@')
        a.sun_path[0] = '\0'; // abstract namespace
    int fd = api().socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    auto n = sendto(fd, data.data(), data.size(), MSG_NOSIGNAL, reinterpret_cast<sockaddr*>(&a),
                    static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path.size()));
    ::close(fd);
    return n == static_cast<ssize_t>(data.size());
}

// LOG-1: journald with fields (LOG-4), else syslog.
class JournalSink : public LogSink {
public:
    explicit JournalSink(std::string name) : name_(std::move(name)) { openlog("switchyard-pipe", LOG_PID, LOG_DAEMON); }
    ~JournalSink() override { closelog(); }
    void write(const LogEvent& event, const std::string& text) override
    {
        int priority = event.level == Level::error  ? LOG_ERR
                       : event.level == Level::warn ? LOG_WARNING
                       : event.level == Level::info ? LOG_INFO
                                                    : LOG_DEBUG;
        auto line = format_fields(event) + (text.empty() ? "" : " " + text);
        std::string m = "MESSAGE=" + line + "\nPRIORITY=" + std::to_string(priority) +
                        "\nSYSLOG_IDENTIFIER=switchyard-pipe\nINSTANCE=" + name_ + "\nEVENT=" + event.name + "\n";
        for (const auto& f : event.fields) {
            std::string key = f.key;
            for (auto& c : key)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            m += key + "=" + f.value + "\n";
        }
        if (!send_datagram("/run/systemd/journal/socket", m))
            syslog(priority, "%s", line.c_str());
    }

private:
    std::string name_;
};

} // namespace

bool thread_become(uid_t uid, gid_t gid)
{
    changed = uid != geteuid() || gid != getegid();
    if (!changed)
        return true;
    saved_gid = getegid();
    saved_groups.resize(static_cast<std::size_t>(getgroups(0, nullptr)));
    getgroups(static_cast<int>(saved_groups.size()), saved_groups.data());
    // Raw system calls change only this thread (IMP-5); glibc would change all threads.
    bool ok = api().syscall(SYS_setgroups, 0, nullptr) == 0 && api().syscall(SYS_setresgid, -1, gid, -1) == 0 &&
              api().syscall(SYS_setresuid, -1, uid, -1) == 0;
    if (!ok)
        thread_restore();
    return ok;
}

void thread_restore()
{
    if (!changed)
        return;
    api().syscall(SYS_setresuid, -1, 0, -1);
    api().syscall(SYS_setresgid, -1, saved_gid, -1);
    api().syscall(SYS_setgroups, saved_groups.size(), saved_groups.data());
    changed = false;
}

bool german_language()
{
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* v = api().getenv(name);
        if (v && *v)
            return is_german(v);
    }
    return false;
}

std::optional<std::string> socket_dir_base(bool root)
{
    if (root)
        return "/run/switchyard-pipe";
    const char* runtime = api().getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime)
        return std::nullopt;
    return std::string(runtime) + "/switchyard-pipe";
}

std::unique_ptr<LogSink> make_service_sink(const std::string& name)
{
    return std::make_unique<JournalSink>(name);
}

void notify_ready()
{
    const char* socket = api().getenv("NOTIFY_SOCKET");
    if (socket)
        send_datagram(socket, "READY=1");
}

} // namespace swp::posix
