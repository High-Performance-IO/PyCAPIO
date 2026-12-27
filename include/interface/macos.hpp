/**
 * @file macos.hpp
 * @brief The Linux names that the client of CAPIO uses, on macOS.
 *
 * CAPIO's posix component is written for Linux. PyCAPIO compiles its classes as they are: they make
 * their calls to the kernel through the class Kernel, which src/interface/macos.cpp implements with
 * libc in place of CAPIO's src/kernel.cpp. This header gives them the names of Linux that macOS
 * lacks, and the headers in interface/macos stand in for the headers of Linux that they include.
 * Every file is compiled with this header included first.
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

// The numbers of Linux on arm64 that CAPIO's code compares with. The real <sys/syscall.h> of macOS
// has other ones, and interface/macos/sys/syscall.h stands in for it. Only SYS_gettid is called, by
// the code of CAPIO that the server shares: the syscall_no_intercept of include/compat answers it
#define SYS_gettid 178
#define SYS_clone 220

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

#endif // PYCAPIO_INTERFACE_MACOS_HPP
