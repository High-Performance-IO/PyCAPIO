#include "PosixBindings.hpp"

#include <climits>

#include <sys/mount.h>

std::map<std::string, std::variant<long, double>>
OsSystem::own_stat_fields(const struct stat &info) {
    const auto &birth = info.st_birthtimespec;
    return {{"st_flags", static_cast<long>(info.st_flags)},
            {"st_gen", static_cast<long>(info.st_gen)},
            {"st_birthtime", static_cast<double>(birth.tv_sec) + 1e-9 * birth.tv_nsec}};
}

long OsSystem::name_max(const struct statfs &) { return NAME_MAX; }
