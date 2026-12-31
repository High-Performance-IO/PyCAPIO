#include "OsSystem.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <vector>

#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma GCC visibility push(default)
#include <libcapio.hpp>
#pragma GCC visibility pop

#include "common/constants.hpp"
#include "common/platform.hpp"

static_assert(OsSystem::STATX_DEFAULT_MASK == (STATX_BASIC_STATS | STATX_BTIME));

namespace {

/// Copy bytes between descriptors in user space when macOS lacks the Linux kernel syscall.
long copy_loop(const int in, off_t *in_offset, const int out, off_t *out_offset,
               const size_t count) {
    std::vector<char> buffer(std::min<size_t>(count, 1024 * 1024));
    long copied = 0;
    while (static_cast<size_t>(copied) < count) {
        const size_t wanted = std::min(buffer.size(), count - static_cast<size_t>(copied));
        const long bytes    = in_offset != nullptr ? ::pread(in, buffer.data(), wanted, *in_offset)
                                                   : ::read(in, buffer.data(), wanted);
        if (bytes <= 0) {
            return bytes < 0 && copied == 0 ? -errno : copied;
        }
        long written = 0;
        while (written < bytes) {
            const char *data = buffer.data() + written;
            const long done  = out_offset != nullptr
                                   ? ::pwrite(out, data, static_cast<size_t>(bytes - written),
                                              *out_offset + written)
                                   : ::write(out, data, static_cast<size_t>(bytes - written));
            if (done < 0) {
                break;
            }
            written += done;
        }
        const int error = errno;
        if (in_offset != nullptr) {
            *in_offset += written;
        } else if (written < bytes) {
            ::lseek(in, written - bytes, SEEK_CUR);
        }
        if (out_offset != nullptr) {
            *out_offset += written;
        }
        copied += written;
        if (written < bytes) {
            return copied == 0 ? -error : copied;
        }
    }
    return copied;
}

} // namespace

StatTimes OsSystem::stat_times(const struct stat &info) {
    return {info.st_atimespec, info.st_mtimespec, info.st_ctimespec};
}

std::map<std::string, std::variant<long, double>>
OsSystem::own_stat_fields(const struct stat &info) {
    const auto &birth = info.st_birthtimespec;
    return {{"st_flags", static_cast<long>(info.st_flags)},
            {"st_gen", static_cast<long>(info.st_gen)},
            {"st_birthtime", static_cast<double>(birth.tv_sec) + 1e-9 * birth.tv_nsec}};
}

long OsSystem::fstatfs(const int fd, StatFsInfo &out) {
    struct statfs info{};
    const long result = CapioClient::fstatfs(fd, &info);
    if (result == 0) {
        out.type    = static_cast<long>(info.f_type);
        out.bsize   = static_cast<long>(info.f_bsize);
        out.blocks  = static_cast<uint64_t>(info.f_blocks);
        out.bfree   = static_cast<uint64_t>(info.f_bfree);
        out.bavail  = static_cast<uint64_t>(info.f_bavail);
        out.files   = static_cast<uint64_t>(info.f_files);
        out.ffree   = static_cast<uint64_t>(info.f_ffree);
        out.namelen = NAME_MAX;
    }
    return result;
}

long OsSystem::statx(const int dirfd, const char *path, const int flags, const unsigned mask,
                     StatxInfo &out) {
    struct statx info{};
    const long result = CapioClient::statx(dirfd, path, flags, mask, &info);
    if (result == 0) {
        const auto to_ns = [](const struct statx_timestamp &ts) {
            return static_cast<long long>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
        };
        out.mask     = info.stx_mask;
        out.mode     = info.stx_mode;
        out.ino      = info.stx_ino;
        out.nlink    = info.stx_nlink;
        out.uid      = info.stx_uid;
        out.gid      = info.stx_gid;
        out.size     = info.stx_size;
        out.blocks   = info.stx_blocks;
        out.blksize  = info.stx_blksize;
        out.atime_ns = to_ns(info.stx_atime);
        out.btime_ns = to_ns(info.stx_btime);
        out.ctime_ns = to_ns(info.stx_ctime);
        out.mtime_ns = to_ns(info.stx_mtime);
        return 0;
    }
    if (result != -ENOSYS) {
        return result;
    }
    struct stat fallback{};
    long st_result = 0;
    if (path != nullptr && path[0] == '\0' && (flags & AT_EMPTY_PATH) != 0) {
        st_result = dirfd == AT_FDCWD ? CapioClient::stat(".", &fallback)
                                      : CapioClient::fstat(dirfd, &fallback);
    } else {
        st_result = CapioClient::fstatAt(dirfd, path, &fallback, flags & AT_SYMLINK_NOFOLLOW);
    }
    if (st_result != 0) {
        return st_result;
    }
    const auto ts_ns = [](const timespec &ts) {
        return static_cast<long long>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    };
    out.mask     = STATX_DEFAULT_MASK;
    out.mode     = fallback.st_mode;
    out.ino      = fallback.st_ino;
    out.nlink    = fallback.st_nlink;
    out.uid      = fallback.st_uid;
    out.gid      = fallback.st_gid;
    out.size     = static_cast<uint64_t>(fallback.st_size);
    out.blocks   = static_cast<uint64_t>(fallback.st_blocks);
    out.blksize  = static_cast<uint32_t>(fallback.st_blksize);
    out.atime_ns = ts_ns(fallback.st_atimespec);
    out.btime_ns = ts_ns(fallback.st_birthtimespec);
    out.ctime_ns = ts_ns(fallback.st_ctimespec);
    out.mtime_ns = ts_ns(fallback.st_mtimespec);
    return 0;
}

long OsSystem::close_range(const unsigned first, const unsigned last, const unsigned flags) {
    const long result = CapioClient::closeRange(first, last, flags);
    if (result != -ENOSYS) {
        return result;
    }
    if (first > last) {
        return -EINVAL;
    }
    const auto end = std::min<long>(last, ::getdtablesize() - 1L);
    for (long fd = first; fd <= end; ++fd) {
        if ((flags & CLOSE_RANGE_CLOEXEC) != 0) {
            CapioClient::fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC);
        } else {
            CapioClient::close(static_cast<int>(fd));
        }
    }
    return 0;
}

long OsSystem::sync_file_range(const int fd, const off_t offset, const off_t count,
                               const unsigned flags) {
    const long result = CapioClient::syncFileRange(fd, offset, count, flags);
    return result == -ENOSYS ? CapioClient::fsync(fd) : result;
}

long OsSystem::copy_file_range(const int src, off_t *src_offset, const int dst, off_t *dst_offset,
                               const size_t count) {
    const long result = CapioClient::copyFileRange(src, src_offset, dst, dst_offset, count, 0);
    return result == -ENOSYS ? copy_loop(src, src_offset, dst, dst_offset, count) : result;
}

long OsSystem::sendfile(const int out_fd, const int in_fd, off_t *offset, const size_t count) {
    const long result = CapioClient::sendfile(out_fd, in_fd, offset, count);
    return result == -ENOSYS ? copy_loop(in_fd, offset, out_fd, nullptr, count) : result;
}
