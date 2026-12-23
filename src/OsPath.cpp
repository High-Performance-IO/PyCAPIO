#include "OsPath.hpp"

#include <cerrno>
#include <climits>
#include <filesystem>
#include <optional>

#include <sys/stat.h>
#include <sys/syscall.h>

#include "libcapio.hpp"

namespace {
/// The metadata of @p path, nothing if it does not exist
std::optional<struct stat> find(const std::filesystem::path &path) {
    struct stat info{};
    const long result = libcapio_stat(path, &info);
    if (result == -ENOENT || result == -ENOTDIR) {
        return {};
    }
    if (result < 0) {
        throw CapioOsError(static_cast<int>(-result), path);
    }
    return info;
}

struct stat metadata(const std::filesystem::path &path) {
    const auto info = find(path);
    if (!info) {
        throw CapioOsError(ENOENT, path);
    }
    return *info;
}
} // namespace

bool OsPath::exists(const std::filesystem::path &path) { return find(path).has_value(); }

bool OsPath::isfile(const std::filesystem::path &path) {
    const auto info = find(path);
    return info && S_ISREG(info->st_mode);
}

bool OsPath::isdir(const std::filesystem::path &path) {
    const auto info = find(path);
    return info && S_ISDIR(info->st_mode);
}

uintmax_t OsPath::getsize(const std::filesystem::path &path) { return metadata(path).st_size; }

std::string OsPath::basename(const std::filesystem::path &path) { return path.filename().string(); }

std::string OsPath::dirname(const std::filesystem::path &path) {
    return path.parent_path().string();
}

std::string OsPath::abspath(const std::filesystem::path &path) {
    std::filesystem::path absolute = path;
    if (!path.is_absolute()) {
        std::string directory(PATH_MAX, '\0'); // may be a CAPIO one, which the kernel does not know
        const long result = libcapio_syscall(SYS_getcwd, reinterpret_cast<long>(directory.data()),
                                             static_cast<long>(directory.size()));
        if (result < 0) {
            throw CapioOsError(static_cast<int>(-result));
        }
        absolute = std::filesystem::path(directory.c_str()) / path;
    }
    std::string normal = absolute.lexically_normal().string();
    while (normal.size() > 1 && normal.back() == '/') {
        normal.pop_back();
    }
    return normal;
}

std::pair<std::string, std::string> OsPath::splitext(const std::filesystem::path &path) {
    return {path.stem().string(), path.extension().string()};
}

bool OsPath::isabs(const std::filesystem::path &p) { return p.is_absolute(); }

std::string OsPath::normpath(const std::filesystem::path &p) {
    return p.lexically_normal().string();
}

std::string OsPath::relpath(const std::filesystem::path &path, const std::filesystem::path &start) {
    return std::filesystem::relative(path, start).string();
}

double OsPath::getmtime(const std::filesystem::path &path) {
    const auto info = metadata(path);
    return static_cast<double>(info.st_mtim.tv_sec) + 1e-9 * info.st_mtim.tv_nsec;
}

bool OsPath::samefile(const std::filesystem::path &p1, const std::filesystem::path &p2) {
    const auto first = metadata(p1), second = metadata(p2);
    return first.st_dev == second.st_dev && first.st_ino == second.st_ino;
}

std::pair<std::string, std::string> OsPath::split(const std::filesystem::path &p) {
    return {p.parent_path().string(), p.filename().string()};
}

std::string OsPath::normcase(const std::filesystem::path &p) { return p.string(); }

std::string OsPath::realpath(const std::filesystem::path &path) {
    if (libcapio_is_capio_path(path)) {
        const std::filesystem::path resolved = libcapio_resolve(path);
        // There are no symbolic links in memory
        return libcapio_in_memory() ? resolved.string()
                                    : std::filesystem::weakly_canonical(resolved).string();
    }
    try {
        return std::filesystem::canonical(path).string();
    } catch (const std::filesystem::filesystem_error &) {
        return "";
    }
}

std::string OsPath::join(const std::filesystem::path &path1, const std::filesystem::path &path2) {
    if (path1.empty() && path2.empty()) {
        return "";
    }
    if (path1.empty() && !path2.empty()) {
        return path2.string();
    }
    if (path2.empty() && !path1.empty()) {
        return path1.string();
    }

    return (path1 / path2).string();
}
