#ifndef PYCAPIO_PLATFORM_HPP
#define PYCAPIO_PLATFORM_HPP

#include <map>
#include <string>
#include <variant>

#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

/**
 * @brief What PyCAPIO asks the operating system about the server and its shared memory.
 *
 * Linux answers through @c /dev/shm and @c /proc, which macOS does not have. The metadata of files
 * that only one of the two has is here too.
 */
class Platform {
  public:
    /// @brief Whether the shared memory object @p name exists.
    /// @param name Name that CAPIO gives to the object.
    static bool shm_exists(const std::string &name);

    /// @brief Whether the shared memory object @p name exists and has its size.
    /// @param name Name that CAPIO gives to the object.
    static bool shm_ready(const std::string &name);

    /// @brief Whether a workflow has a server.
    ///
    /// On Linux a server that was killed counts, until its shared memory is removed. On macOS,
    /// where a user cannot remove it, that server does not count: CAPIO replaces what it left.
    /// @param workflow Name of the workflow.
    static bool server_exists(const std::string &workflow);

    /// @brief Remove the queue of the requests that a killed server left, so that it is not taken
    /// for the one of the next server. Only on macOS: see server_exists().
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
};

#endif // PYCAPIO_PLATFORM_HPP
