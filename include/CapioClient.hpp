#ifndef PYCAPIO_CAPIO_CLIENT_HPP
#define PYCAPIO_CAPIO_CLIENT_HPP

#include <filesystem>
#include <optional>
#include <string>

/**
 * @brief One variant of the CAPIO client.
 *
 * CAPIO builds its client twice from the same sources, for files in the memory of the server and
 * for files on the file system. PyCAPIO does the same: each variant is a library of its own, next
 * to the Python module, and a process loads the one it uses (see libcapio_init()).
 *
 * src/client/CapioClient.cpp implements it. The functions may be called from any thread.
 */
struct CapioClient {
    /// @brief Whether CAPIO files are in the memory of the server
    bool in_memory;

    /// @brief Become a client of the server, which must be ready. CAPIO reads its names from the
    /// environment
    void (*connect)();

    /// @brief Tell the server that this process is done
    /// @return the thread id the server knew this process by, or -1 if it was not a client
    long (*disconnect)();

    /// @brief Free the client that disconnect() ended, and its queues: the server uses them until
    /// it has removed that of its replies
    void (*release)();

    /// @brief Run a system call: see libcapio_syscall()
    long (*syscall)(long number, long arg0, long arg1, long arg2, long arg3, long arg4, long arg5);

    /// @brief The resolved CAPIO directory
    const std::filesystem::path &(*capio_dir)();

    /// @brief The absolute path of a path if CAPIO handles it, nothing otherwise
    std::optional<std::string> (*capio_path)(const std::filesystem::path &path, int dirfd);

    /// @brief The path of the CAPIO file of a descriptor, nothing if it is not one
    std::optional<std::string> (*fd_path)(int fd);

    void (*flush)();                ///< See libcapio_flush()
    void (*fork_prepare)();         ///< See libcapio_fork_prepare()
    void (*fork_parent)(int child); ///< See libcapio_fork_parent()
    void (*fork_child)();           ///< See libcapio_fork_child()
};

/// @brief Name of the function of a client library that returns its CapioClient
constexpr char PYCAPIO_CLIENT_SYMBOL[] = "pycapio_client";

/// @brief Type of that function
using CapioClientGetter = const CapioClient *(*)();

#endif // PYCAPIO_CAPIO_CLIENT_HPP
