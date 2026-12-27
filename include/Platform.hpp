#ifndef PYCAPIO_PLATFORM_HPP
#define PYCAPIO_PLATFORM_HPP

#include <cstddef>
#include <map>
#include <string>
#include <variant>

#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

/**
 * @brief What differs between Linux and macOS in PyCAPIO's own code.
 *
 * The server: how a process is told from a later one, where the processes of a user share a file,
 * and what a killed process leaves. The fields of the metadata of files that only one of the two
 * has. And the calls of Linux that the libcapio_* functions make when CAPIO does not take them, and
 * that CAPIO's Kernel does not have: macOS lacks them, or has them with other arguments. The calls
 * that Kernel has are made through it, whose source file for macOS is src/interface/macos.cpp.
 */
class Platform {
  public:
    /// @brief Whether the shared memory object @p name was left by a process that has ended.
    ///
    /// Only on macOS, where a user cannot remove it: CAPIO writes the id of the process that made
    /// it there, and replaces it. On Linux it counts until it is removed.
    /// @param name Name that CAPIO gives to the object.
    static bool left_by_ended_process(const std::string &name);

    /// @brief Remove the queue of the requests that a killed server left, so that it is not taken
    /// for the one of the next server. Only on macOS: see left_by_ended_process().
    /// @param name Name that CAPIO gives to the queue.
    static void remove_stale_queue(const std::string &name);

    /// @brief Path of a file that the processes of a user share, and that a restart may remove.
    /// @param name Name of the file.
    static std::string shared_file(const std::string &name);

    /// @brief When a process started, which tells it from a later one with the same id.
    /// @param pid Process to ask about.
    /// @return A string without spaces, empty if the process is not running.
    static std::string start_time(pid_t pid);

    /// @brief The fields of @c os.stat_result that Python has on this system only.
    /// @param info Metadata of a file.
    /// @return The value of each field, by name. None on Linux.
    static std::map<std::string, std::variant<long, double>>
    own_stat_fields(const struct stat &info);

    /// @brief The longest file name of a file system.
    /// @param info Metadata of the file system.
    static long name_max(const struct statfs &info);

    /**
     * @name Calls of Linux
     *
     * What the calls of the same name do on Linux, where glibc has them. Like the functions of
     * libc, they return -1 and set @c errno on error.
     * @{
     */
    /// @brief Fills @p buffer with @c linux_dirent64 records.
    static long getdents64(int fd, char *buffer, size_t size);
    static long copy_file_range(int in, loff_t *in_offset, int out, loff_t *out_offset,
                                size_t count);
    static long sendfile(int out, int in, loff_t *offset, size_t count);
    static long splice(int in, loff_t *in_offset, int out, loff_t *out_offset, size_t count,
                       unsigned flags);
    static int sync_file_range(int fd, off_t offset, off_t count, unsigned flags);
    static long getxattr(const char *path, const char *name, void *value, size_t size,
                         bool follow_symlinks);
    static long fgetxattr(int fd, const char *name, void *value, size_t size);
    static long flistxattr(int fd, char *names, size_t size);
    /// @}
};

#endif // PYCAPIO_PLATFORM_HPP
