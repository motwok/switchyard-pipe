// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/error.hpp"

#include <grp.h>
#include <netdb.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <string>

namespace swp::posix {

// System functions used by the platform layer; tests replace entries to reach error paths.
struct Api {
    int (*socket)(int, int, int) = ::socket;
    int (*bind)(int, const sockaddr*, socklen_t) = ::bind;
    int (*listen)(int, int) = ::listen;
    int (*connect)(int, const sockaddr*, socklen_t) = ::connect;
    int (*accept)(int, sockaddr*, socklen_t*) = ::accept;
    ssize_t (*recv)(int, void*, size_t, int) = ::recv;
    ssize_t (*send)(int, const void*, size_t, int) = ::send;
    int (*getaddrinfo)(const char*, const char*, const addrinfo*, addrinfo**) = ::getaddrinfo;
    int (*pipe)(int*) = ::pipe;
    int (*lstat)(const char*, struct stat*) = ::lstat;
    int (*fstat)(int, struct stat*) = ::fstat;
    int (*mkdir)(const char*, mode_t) = ::mkdir;
    int (*chmod)(const char*, mode_t) = ::chmod;
    int (*chown)(const char*, uid_t, gid_t) = ::chown;
    int (*access)(const char*, int) = ::access;
    uid_t (*geteuid)() = ::geteuid;
    gid_t (*getegid)() = ::getegid;
    passwd* (*getpwnam)(const char*) = ::getpwnam;
    group* (*getgrnam)(const char*) = ::getgrnam;
    const char* (*getenv)(const char*) = [](const char* name) -> const char* { return ::getenv(name); };
    // Changes the identity of the calling thread only (IMP-5); false on failure.
    bool (*become)(uid_t, gid_t) = nullptr;
    void (*restore)() = nullptr;
#ifdef __linux__
    long (*syscall)(long, ...) = ::syscall;
#endif
#ifdef __APPLE__
    int (*setugid)(uid_t, gid_t) = nullptr; // pthread_setugid_np
#endif
};

Api& api();

// The OS-specific defaults of Api::become and Api::restore.
bool thread_become(uid_t uid, gid_t gid);
void thread_restore();

std::string error_text(int error);
// err_system with the call and the errno text.
Error system_error(const char* call, int error);

// O_NONBLOCK, FD_CLOEXEC and, where it exists, SO_NOSIGPIPE.
void prepare_fd(int fd);

// Flags for send: MSG_NOSIGNAL where it exists.
int send_flags();

} // namespace swp::posix
