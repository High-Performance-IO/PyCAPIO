#ifndef PYCAPIO_OS_SYSTEM_HPP
#define PYCAPIO_OS_SYSTEM_HPP

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <map>
#include <string>
#include <variant>

#include <sys/stat.h>
#include <sys/types.h>

/**
 * @brief Access, modification, and metadata-change timestamps extracted from @c struct stat.
 */
struct StatTimes {
    timespec atime{}; ///< Last access time.
    timespec mtime{}; ///< Last modification time.
    timespec ctime{}; ///< Last status-change time.
};

/**
 * @brief Portable representation of the fields returned by @c pycapio_fstatfs.
 */
struct StatFsInfo {
    long type{};         ///< Filesystem type identifier.
    long bsize{};        ///< Optimal transfer block size.
    uint64_t blocks{};   ///< Total data blocks in the filesystem.
    uint64_t bfree{};    ///< Free blocks in the filesystem.
    uint64_t bavail{};   ///< Free blocks available to unprivileged users.
    uint64_t files{};    ///< Total file nodes in the filesystem.
    uint64_t ffree{};    ///< Free file nodes in the filesystem.
    long namelen{};      ///< Maximum length of filenames.
};

/**
 * @brief Portable representation of the fields returned by @c pycapio_statx.
 */
struct StatxInfo {
    uint32_t mask{};         ///< Bitmask of populated fields.
    uint16_t mode{};         ///< File type and permission bits.
    uint64_t ino{};          ///< Inode number.
    uint32_t nlink{};        ///< Number of hard links.
    uint32_t uid{};          ///< Owner user ID.
    uint32_t gid{};          ///< Owner group ID.
    uint64_t size{};         ///< File size in bytes.
    uint64_t blocks{};       ///< Number of 512-byte blocks allocated.
    uint32_t blksize{};      ///< Preferred I/O block size.
    long long atime_ns{};    ///< Last access time in nanoseconds since epoch.
    long long btime_ns{};    ///< Creation time in nanoseconds since epoch.
    long long ctime_ns{};    ///< Last status-change time in nanoseconds since epoch.
    long long mtime_ns{};    ///< Last modification time in nanoseconds since epoch.
};

/**
 * @brief Operating-system differences kept in PyCAPIO's Python bindings.
 *
 * Implemented separately in @c src/platform/linux.cpp and @c src/platform/macos.cpp so no caller
 * needs platform conditionals. Handles OS-specific @c struct stat / @c struct statfs / @c struct
 * statx layouts and provides portable fallbacks for Linux-only calls when @c CapioClient returns
 * @c -ENOSYS on macOS.
 */
class OsSystem {
  public:
    /// @brief Default @c statx mask matching @c STATX_BASIC_STATS | @c STATX_BTIME.
    static constexpr unsigned STATX_DEFAULT_MASK = 0x000007ffU | 0x00000800U;

    /// @brief Extract access, modification, and status-change timestamps from @p info.
    /// @param info Metadata populated by @c stat / @c fstat.
    /// @return Timestamps in @c timespec form.
    static StatTimes stat_times(const struct stat &info);

    /// @brief Extra @c os.stat_result fields that Python exposes on the current system only.
    /// @param info Metadata populated by @c stat / @c fstat.
    /// @return Mapping of field name to value (empty on Linux).
    static std::map<std::string, std::variant<long, double>>
    own_stat_fields(const struct stat &info);

    /// @brief Retrieve filesystem metadata for @p fd through @c CapioClient.
    /// @param fd Open file descriptor.
    /// @param out Output structure populated on success.
    /// @return @c 0 on success, or negated @c errno on failure.
    static long fstatfs(int fd, StatFsInfo &out);

    /// @brief Retrieve extended file metadata through @c CapioClient.
    /// @param dirfd Base directory descriptor or @c AT_FDCWD.
    /// @param path Target path.
    /// @param flags @c AT_* flags.
    /// @param mask @c STATX_* field bitmask.
    /// @param out Output structure populated on success.
    /// @return @c 0 on success, or negated @c errno on failure.
    static long statx(int dirfd, const char *path, int flags, unsigned mask, StatxInfo &out);

    /// @brief Close or mark close-on-exec descriptors in [@p first, @p last] via @c CapioClient.
    /// @param first First descriptor in range (inclusive).
    /// @param last Last descriptor in range (inclusive).
    /// @param flags @c CLOSE_RANGE_* flags.
    /// @return @c 0 on success, or negated @c errno on failure.
    static long close_range(unsigned first, unsigned last, unsigned flags);

    /// @brief Synchronize a byte range of @p fd via @c CapioClient, falling back to @c fsync on
    /// systems without @c sync_file_range.
    /// @param fd Open file descriptor.
    /// @param offset Start offset.
    /// @param count Length in bytes.
    /// @param flags @c SYNC_FILE_RANGE_* flags.
    /// @return @c 0 on success, or negated @c errno on failure.
    /// @throws CapioUnsupportedError In memory mode on a CAPIO descriptor.
    static long sync_file_range(int fd, off_t offset, off_t count, unsigned flags);

    /// @brief Copy up to @p count bytes between @p src and @p dst via @c CapioClient.
    /// @param src Source descriptor.
    /// @param src_offset Optional pointer to source offset (updated on return).
    /// @param dst Destination descriptor.
    /// @param dst_offset Optional pointer to destination offset (updated on return).
    /// @param count Maximum bytes to copy.
    /// @return Bytes copied, or negated @c errno on failure.
    static long copy_file_range(int src, off_t *src_offset, int dst, off_t *dst_offset,
                                size_t count);

    /// @brief Copy up to @p count bytes from @p in_fd to @p out_fd via @c CapioClient.
    /// @param out_fd Destination descriptor.
    /// @param in_fd Source descriptor.
    /// @param offset Optional pointer to source offset (updated on return).
    /// @param count Maximum bytes to copy.
    /// @return Bytes copied, or negated @c errno on failure.
    static long sendfile(int out_fd, int in_fd, off_t *offset, size_t count);
};

#endif // PYCAPIO_OS_SYSTEM_HPP
