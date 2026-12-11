// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#ifdef _WIN32

#include "platform/windows/loop.hpp"

#include <gtest/gtest.h>

#include <string>

namespace swp::win::test {

struct Peer : Stream::Handler {
    StreamPtr stream;
    std::string data;
    std::vector<std::string> messages;
    bool ended = false, error = false;
    int drained = 0;
    void on_data(ByteView d) override
    {
        data.append(reinterpret_cast<const char*>(d.data()), d.size());
        messages.emplace_back(reinterpret_cast<const char*>(d.data()), d.size());
    }
    void on_end(bool e) override
    {
        ended = true;
        error = e;
    }
    void on_drained() override { ++drained; }
    void send(std::string_view s) { stream->write({reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}); }
    void take(StreamPtr s)
    {
        stream = std::move(s);
        if (stream)
            stream->start(this);
    }
};

// Restores the API table.
struct SavedApi {
    Api saved = api();
    ~SavedApi() { api() = saved; }
};

// Runs the loop until pred holds or 5 s passed.
inline void until(IocpLoop& loop, const std::function<bool()>& pred)
{
    auto limit = loop.add_timer(Millis(5000), [&loop] { loop.quit(); });
    std::function<void()> check = [&] {
        if (pred())
            return loop.quit();
        loop.add_timer(Millis(5), check);
    };
    loop.post(check);
    loop.run();
    loop.cancel_timer(limit);
}

inline void spin(IocpLoop& loop, Millis d)
{
    loop.add_timer(d, [&loop] { loop.quit(); });
    loop.run();
}

} // namespace swp::win::test
#endif
