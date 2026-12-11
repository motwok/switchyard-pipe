// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/api.hpp"
#include "platform/posix/system.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <os/log.h>
#include <sys/kauth.h>

extern "C" int pthread_setugid_np(uid_t uid, gid_t gid);

namespace swp::posix {

namespace {

thread_local bool changed = false;

// LOG-1: Unified Logging, subsystem de.mo2000.switchyard-pipe, category <name>.
class OsLogSink : public LogSink {
public:
    explicit OsLogSink(const std::string& name) : log_(os_log_create("de.mo2000.switchyard-pipe", name.c_str())) {}
    void write(const LogEvent& event, const std::string& text) override
    {
        os_log_type_t type = event.level == Level::error  ? OS_LOG_TYPE_ERROR
                             : event.level == Level::warn ? OS_LOG_TYPE_DEFAULT
                             : event.level == Level::info ? OS_LOG_TYPE_INFO
                                                          : OS_LOG_TYPE_DEBUG;
        auto line = format_fields(event) + (text.empty() ? "" : " " + text);
        os_log_with_type(log_, type, "%{public}s", line.c_str());
    }

private:
    os_log_t log_;
};

} // namespace

// Deprecated since macOS 26, still the only per-thread identity (IMP-5).
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
bool thread_become(uid_t uid, gid_t gid)
{
    changed = uid != geteuid() || gid != getegid();
    return !changed || pthread_setugid_np(uid, gid) == 0; // IMP-5
}

void thread_restore()
{
    if (changed)
        pthread_setugid_np(KAUTH_UID_NONE, KAUTH_GID_NONE);
    changed = false;
}
#pragma clang diagnostic pop

bool german_language()
{
    CFArrayRef languages = CFLocaleCopyPreferredLanguages();
    char tag[64] = {};
    if (CFArrayGetCount(languages) > 0)
        CFStringGetCString(static_cast<CFStringRef>(CFArrayGetValueAtIndex(languages, 0)), tag, sizeof tag,
                           kCFStringEncodingUTF8);
    CFRelease(languages);
    return is_german(tag);
}

std::optional<std::string> socket_dir_base(bool root)
{
    if (root)
        return "/tmp/switchyard-pipe";
    const char* tmp = api().getenv("TMPDIR");
    if (!tmp || !*tmp)
        return std::nullopt;
    std::string dir = tmp;
    while (dir.size() > 1 && dir.back() == '/')
        dir.pop_back();
    return dir + "/switchyard-pipe";
}

std::unique_ptr<LogSink> make_service_sink(const std::string& name)
{
    return std::make_unique<OsLogSink>(name);
}

void notify_ready() {}

} // namespace swp::posix
