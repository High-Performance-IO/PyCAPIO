#ifndef PYCAPIO_CAPIO_CLIENT_HPP
#define PYCAPIO_CAPIO_CLIENT_HPP

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>

/**
 * @brief The CAPIO client of the process.
 *
 * CAPIO builds its client twice from the same sources, for files in the memory of the server and
 * for files on the file system. PyCAPIO does the same: the module is built once for each variant,
 * with the classes of CAPIO's posix component, and pycapio imports the one that @c CAPIO_VARIANT
 * names (see CMakeLists.txt). The libcapio_* functions call the handlers of those classes, after
 * enter().
 *
 * src/client/CapioClient.cpp implements it. The functions may be called from any thread.
 */
namespace capio_client {

/// @brief Whether CAPIO files are in the memory of the server
constexpr bool in_memory = CAPIO_MEM_STREAM;

/// @brief Become a client of the server, which must be ready. CAPIO reads its names from the
/// environment
void connect();

/// @brief Tell the server that this process is done
/// @return the thread id the server knew this process by, or -1 if it was not a client
long disconnect();

/// @brief Free the client that disconnect() ended, and its queues: the server uses them until it
/// has removed that of its replies
void release();

/// @brief The resolved CAPIO directory
const std::filesystem::path &capio_dir();

/// @brief The absolute path of a path if CAPIO handles it, nothing otherwise
std::optional<std::string> capio_path(const std::filesystem::path &path, int dirfd);

/// @brief The path of the CAPIO file of a descriptor, nothing if it is not one
std::optional<std::string> fd_path(int fd);

void flush();                ///< See libcapio_flush()
void fork_prepare();         ///< See libcapio_fork_prepare()
void fork_parent(int child); ///< See libcapio_fork_parent()
void fork_child();           ///< See libcapio_fork_child()

/**
 * @brief Make the client of the process the one of this thread, for a handler to run.
 *
 * What the hook of CAPIO's interception library does around an intercepted call. The threads of
 * the process share one CAPIO client, as they share their descriptors: one call at a time talks to
 * the server.
 *
 * @return The lock to hold while the handler runs. It owns nothing while the process is not a
 * client, and no handler must run.
 */
std::unique_lock<std::mutex> enter();

} // namespace capio_client

#endif // PYCAPIO_CAPIO_CLIENT_HPP
