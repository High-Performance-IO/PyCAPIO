#include "PosixBindings.hpp"

#include <sys/statfs.h>

std::map<std::string, std::variant<long, double>> OsSystem::own_stat_fields(const struct stat &) {
    return {};
}

long OsSystem::name_max(const struct statfs &info) { return static_cast<long>(info.f_namelen); }
