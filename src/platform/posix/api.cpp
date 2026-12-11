// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/api.hpp"

#include <fcntl.h>

#include <cstring>

namespace swp::posix {

Api& api()
{
    static Api a = [] {
        Api x;
        x.become = thread_become;
        x.restore = thread_restore;
        return x;
    }();
    return a;
}

std::string error_text(int error)
{
    return std::strerror(error);
}

Error system_error(const char* call, int error)
{
    return make_error("err_system", {call, error_text(error)});
}

void prepare_fd(int fd)
{
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
}

int send_flags()
{
#ifdef MSG_NOSIGNAL
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}

} // namespace swp::posix
