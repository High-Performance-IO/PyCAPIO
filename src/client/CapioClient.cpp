/*
 * The CAPIO client of the process. Compiled into each variant of the module, with the classes of
 * CAPIO's posix component and CAPIO_MEM_STREAM set to 1 or 0: see CMakeLists.txt.
 */
#include "CapioClient.hpp"

#include <climits>
#include <cstdlib>
#include <memory>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common/path.hpp"

#include "handlers/capio_process.hpp"
#include "utils/client_requests.hpp"
#include "utils/kernel.hpp"
#include "utils/path_resolver.hpp"
#include "utils/process_state.hpp"
#include "utils/thread_context.hpp"

namespace {

bool connected = false;

/// The client of the process. CAPIO keeps one for each thread, and its server knows the
/// descriptors by thread: a Python file object is used from any thread, so they share this one.
ThreadContext *client = nullptr;

/// Protects the client. Replaced in the child of a fork, where its owner may not exist
auto client_mutex = std::make_unique<std::mutex>();

/// The client that disconnect() ended, until release()
ThreadContext *ended = nullptr;

/// Whether the parent of the next forked child announces it to the server
bool announces_child = false;

/// CAPIO_DIR as it was given: it may reach the real one through a symbolic link
std::filesystem::path given_capio_dir;

/// Point the variables of CAPIO, which are of the thread, to the client of the process
void use_client() {
    thread_context  = client;
    cache           = client != nullptr ? &client->getCache() : nullptr;
    client_requests = client != nullptr ? &client->getRequests() : nullptr;
}

bool under(const std::filesystem::path &directory, const std::filesystem::path &path) {
    return !directory.empty() && PathResolver::isPrefix(directory, path);
}

} // namespace

void capio_client::connect() {
    const std::lock_guard lock(*client_mutex);
    given_capio_dir = PathResolver::normalPath(std::filesystem::absolute(std::getenv("CAPIO_DIR")));

    // As the constructor of CAPIO's interception library does
    if (process_state == nullptr) {
        FileDescriptorTable::protectAcrossFork();
        // with the CAPIO descriptors of the program before an exec, if any
        process_state = new ProcessState(ThreadContext::currentTid());
    } else {
        process_state = new ProcessState(); // never deleted, as in CAPIO
    }
    fd_table = &process_state->getFdTable();
    ThreadContext::initialize();
    client = thread_context;
    FS_MODE({
        // As the interception library: the program after an exec writes the files it got too
        for (const int fd : fd_table->fds()) {
            struct stat info{};
            const bool writes = (fd_table->flags(fd) & O_ACCMODE) != O_RDONLY &&
                                fstat(fd, &info) == 0 && !S_ISDIR(info.st_mode);
            client_requests->createFs(fd_table->path(fd), fd,
                                      writes ? CAPIO_FS_PRODUCED_IF_NO_PRODUCER
                                             : CAPIO_FS_NOT_PRODUCED);
        }
    })
    for (const int fd : fd_table->closedByExec()) {
        client_requests->close(fd);
    }
    connected = true;
}

long capio_client::disconnect() {
    const std::lock_guard lock(*client_mutex);
    if (!connected) {
        return -1;
    }
    use_client();
    // A forked child that made no CAPIO call is not a client: it has nothing to end
    long tid = -1;
    if (!ThreadContext::isCreatingProcess()) {
        tid = ThreadContext::currentTid();
        CapioProcess::exitGroup();
    }
    ended  = client;
    client = nullptr;
    use_client();
    connected = false;
    return tid;
}

void capio_client::release() {
    const std::lock_guard lock(*client_mutex);
    delete ended;
    ended = nullptr;
}

const std::filesystem::path &capio_client::capio_dir() { return PathResolver::capioDir(); }

std::optional<std::string> capio_client::capio_path(const std::filesystem::path &path,
                                                    const int dirfd) {
    if (!connected || path.empty()) {
        return {};
    }
    std::filesystem::path absolute = path;
    if (path.is_relative()) {
        if (dirfd != AT_FDCWD) {
            // As CAPIO's PathResolver does
            char link[PATH_MAX + 1]{};
            const auto known = fd_table->findPath(dirfd);
            if (!known &&
                Kernel::readlinkAt(AT_FDCWD, ("/proc/self/fd/" + std::to_string(dirfd)).c_str(),
                                   link, PATH_MAX) < 0) {
                return {};
            }
            absolute = std::filesystem::path(known ? *known : link) / path;
        } else if (PathResolver::isCapioPath(process_state->currentDir())) {
            absolute = process_state->currentDir() / path;
        } else {
            std::error_code error;
            absolute = std::filesystem::current_path(error) / path;
            if (error) {
                return {};
            }
        }
    }
    absolute = PathResolver::normalPath(absolute);
    if (!PathResolver::isCapioPath(absolute) && under(given_capio_dir, absolute)) {
        absolute = PathResolver::normalPath(PathResolver::capioDir() /
                                            absolute.lexically_relative(given_capio_dir));
    }
    if (!PathResolver::isCapioPath(absolute) || is_forbidden_path(absolute.native())) {
        return {};
    }
    return absolute.native();
}

std::optional<std::string> capio_client::fd_path(const int fd) {
    if (!connected || !fd_table->isFile(fd)) {
        return {};
    }
    return fd_table->findPath(fd);
}

void capio_client::flush() {
    const std::lock_guard lock(*client_mutex);
    if (connected && !ThreadContext::isCreatingProcess()) {
        use_client();
        cache->flushWrites();
    }
}

void capio_client::fork_prepare() {
    if (connected) {
        const std::lock_guard lock(*client_mutex);
        use_client();
        cache->flushWrites(); // the child must find what this process wrote
        ThreadContext::noteClone(0);
        announces_child = true;
    }
}

void capio_client::fork_parent(const int child) {
    if (announces_child) {
        const std::lock_guard lock(*client_mutex);
        use_client();
        announces_child = false;
        ThreadContext::cloneParent(child); // does nothing for a fork that failed
    }
}

void capio_client::fork_child() {
    // The lock may be held by a thread that the child does not have: it is left as it is
    static_cast<void>(client_mutex.release());
    client_mutex = std::make_unique<std::mutex>();
    if (connected) {
        use_client();
        ThreadContext::deferSetup(announces_child);
    }
    announces_child = false;
}

std::unique_lock<std::mutex> capio_client::enter() {
    if (!connected) {
        return {};
    }
    std::unique_lock lock(*client_mutex);
    use_client();
    // The child of a fork becomes a client at its first call
    if (ThreadContext::isCreatingProcess()) {
        ThreadContext::settle(true, false);
        client = thread_context;
    }
    return lock;
}
