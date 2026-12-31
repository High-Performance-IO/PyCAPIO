#include "OsSystem.hpp"

#include <sys/stat.h>
#include <sys/statfs.h>

#pragma GCC visibility push(default)
#include <libcapio.hpp>
#pragma GCC visibility pop

static_assert(OsSystem::STATX_DEFAULT_MASK == (STATX_BASIC_STATS | STATX_BTIME));

StatTimes OsSystem::stat_times(const struct stat &info) {
    return {info.st_atim, info.st_mtim, info.st_ctim};
}

std::map<std::string, std::variant<long, double>> OsSystem::own_stat_fields(const struct stat &) {
    return {};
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
        out.namelen = static_cast<long>(info.f_namelen);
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
    }
    return result;
}

long OsSystem::close_range(const unsigned first, const unsigned last, const unsigned flags) {
    return CapioClient::closeRange(first, last, flags);
}

long OsSystem::sync_file_range(const int fd, const off_t offset, const off_t count,
                               const unsigned flags) {
    return CapioClient::syncFileRange(fd, offset, count, flags);
}

long OsSystem::copy_file_range(const int src, off_t *src_offset, const int dst, off_t *dst_offset,
                               const size_t count) {
    return CapioClient::copyFileRange(src, src_offset, dst, dst_offset, count, 0);
}

long OsSystem::sendfile(const int out_fd, const int in_fd, off_t *offset, const size_t count) {
    return CapioClient::sendfile(out_fd, in_fd, offset, count);
}
