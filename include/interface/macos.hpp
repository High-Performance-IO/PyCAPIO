/**
 * @file macos.hpp
 * @brief The Linux names that the client of CAPIO uses, on macOS.
 *
 * CAPIO's posix component is written against the system calls of Linux. PyCAPIO compiles its
 * classes as they are, and they hand what they leave to the kernel to syscall_no_intercept: on
 * macOS that is linux_syscall(), which does with the calls of macOS what Linux does. The headers in
 * interface/macos stand in for those that macOS lacks, and for <sys/syscall.h>, whose numbers have
 * another meaning there. Every file is compiled with this header included first. PyCAPIO's own
 * code uses the types of Linux that the handlers take, but makes no Linux system call.
 *
 * This layer is a workaround, to be removed. PyCAPIO calls CAPIO's handlers directly, and libc
 * when they do not take a call (High-Performance-IO/PyCAPIO#16): what is left is for the handlers,
 * which call syscall_no_intercept themselves. Once they call the kernel through a platform layer
 * (High-Performance-IO/capio#472), this header, linux_syscall() and the headers in interface/macos
 * go away.
 */
#ifndef PYCAPIO_INTERFACE_MACOS_HPP
#define PYCAPIO_INTERFACE_MACOS_HPP

#include <cstdint>

#include <crt_externs.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "common/platform.hpp"

// The numbers that Linux uses on arm64: only the calls that CAPIO's handlers make, which
// linux_syscall() implements, and those that CAPIO compares with
#define SYS_getcwd 17
#define SYS_dup 23
#define SYS_dup3 24
#define SYS_fcntl 25
#define SYS_mkdirat 34
#define SYS_unlinkat 35
#define SYS_statfs 43
#define SYS_ftruncate 46
#define SYS_faccessat 48
#define SYS_chdir 49
#define SYS_fchdir 50
#define SYS_openat 56
#define SYS_close 57
#define SYS_lseek 62
#define SYS_read 63
#define SYS_write 64
#define SYS_pread64 67
#define SYS_pwrite64 68
#define SYS_readlinkat 78
#define SYS_newfstatat 79
#define SYS_fstat 80
#define SYS_fdatasync 83
#define SYS_exit 93
#define SYS_exit_group 94
#define SYS_umask 166
#define SYS_getpid 172
#define SYS_gettid 178
#define SYS_munmap 215
#define SYS_clone 220
#define SYS_mmap 222
#define SYS_renameat2 276
#define SYS_statx 291
#define SYS_close_range 436

#define CLONE_VM 0x00000100
#define CLONE_VFORK 0x00004000
#define CLONE_THREAD 0x00010000

// Flags that macOS lacks: those that are 0 are never set, and the others never reach it
#define O_PATH 0
#define O_DIRECT 0
#define O_NOATIME 0
#define O_LARGEFILE 0
#define AT_EMPTY_PATH 0x1000
#define AT_STATX_FORCE_SYNC 0x20000
#define RENAME_NOREPLACE 1
#define RENAME_EXCHANGE 2
#define F_SETSIG 1010
#define F_GETSIG 1011
#define F_NOTIFY 1026
#define F_SETPIPE_SZ 1031
#define F_GETPIPE_SZ 1032
#define STATX_SIZE 0x200U
#define STATX_BASIC_STATS 0x7ffU
#define STATX_BTIME 0x800U
#define FICLONE 0x40049409
#define FICLONERANGE 0x4020940d

#define AT_PAGESZ 6
#define environ (*_NSGetEnviron())

using loff_t = off64_t;       ///< File offset, as the Linux calls take it
using __u32  = std::uint32_t; ///< Unsigned integer of the kernel headers

/// @brief CAPIO asks only for the page size
inline unsigned long getauxval(unsigned long) { return static_cast<unsigned long>(getpagesize()); }

/// @brief Arguments of clone3, which macOS never calls
struct clone_args {
    std::uint64_t flags; ///< the CLONE_* flags
};

/// @brief Argument of FICLONERANGE
struct file_clone_range {
    std::int64_t src_fd;       ///< the file to clone
    std::uint64_t src_offset;  ///< where from
    std::uint64_t src_length;  ///< how much
    std::uint64_t dest_offset; ///< where to
};

/// @brief A time of statx
struct statx_timestamp {
    std::int64_t tv_sec;     ///< seconds
    std::uint32_t tv_nsec;   ///< nanoseconds
    std::int32_t __reserved; ///< unused
};

/// @brief What statx returns: the fields that CAPIO and PyCAPIO use
struct statx {
    std::uint32_t stx_mask;            ///< which fields are set
    std::uint32_t stx_blksize;         ///< preferred size of the I/O
    std::uint64_t stx_attributes;      ///< always 0
    std::uint32_t stx_nlink;           ///< number of links
    std::uint32_t stx_uid;             ///< owner
    std::uint32_t stx_gid;             ///< group
    std::uint16_t stx_mode;            ///< type and permissions
    std::uint64_t stx_ino;             ///< inode number
    std::uint64_t stx_size;            ///< size in bytes
    std::uint64_t stx_blocks;          ///< blocks of 512 bytes
    std::uint64_t stx_attributes_mask; ///< always 0
    statx_timestamp stx_atime;         ///< last access
    statx_timestamp stx_btime;         ///< creation
    statx_timestamp stx_ctime;         ///< last change of the metadata
    statx_timestamp stx_mtime;         ///< last change of the data
};

namespace pycapio::compat {

/**
 * @brief Do what a system call of Linux does.
 *
 * SYS_gettid returns the id of the process. PyCAPIO has one CAPIO client for each process, and on
 * Linux the id of its main thread is that of the process, on which CAPIO relies when a process
 * forks: macOS gives them different ids.
 *
 * @param number Number of the call, one of the SYS_* above.
 * @param args Its arguments, 0 where there is none.
 * @return The result of the call, or a negated error code: -ENOSYS for a call that is not here.
 */
long linux_syscall(long number, const long (&args)[6]);

} // namespace pycapio::compat

#endif // PYCAPIO_INTERFACE_MACOS_HPP
