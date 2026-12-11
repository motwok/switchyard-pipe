// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "platform/windows/loop.hpp"

namespace swp::win {

enum class HandleKind : std::uint8_t { socket, pipe, message_pipe };

// Stream over an overlapped socket or pipe handle that is associated with the loop. Takes ownership.
StreamPtr make_stream(IocpLoop& loop, HANDLE handle, HandleKind kind, std::string peer = {});

// "a.b.c.d:port" or "[v6]:port".
std::string address_text(const sockaddr* address);

} // namespace swp::win
