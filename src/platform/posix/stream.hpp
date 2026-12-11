// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "platform/posix/loop.hpp"

#include <sys/socket.h>

namespace swp::posix {

// Stream over a connected, non-blocking socket; takes ownership.
StreamPtr make_stream(PosixLoop& loop, int fd, std::string peer = {});

// "a.b.c.d:port" or "[v6]:port".
std::string address_text(const sockaddr* address);

} // namespace swp::posix
