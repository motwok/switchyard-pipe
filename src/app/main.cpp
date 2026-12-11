// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/app.hpp"

#ifdef _WIN32
#include "platform/windows/system.hpp"

int wmain(int argc, wchar_t** argv)
{
    swp::win::WinSystem system;
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i)
        args.push_back(swp::win::utf8(argv[i]));
    return swp::run_main(args, system);
}
#else
#include "platform/posix/system.hpp"

int main(int argc, char** argv)
{
    swp::posix::PosixSystem system;
    return swp::run_main(std::vector<std::string>(argv + 1, argv + argc), system);
}
#endif
