/*
 * A variant of the CAPIO client. Compiled once for each, with the classes of CAPIO's posix
 * component and CAPIO_MEM_STREAM set to 1 or 0: see CMakeLists.txt.
 */
#include "CapioClient.hpp"

#include <cstdlib>
#include <memory>
#include <mutex>
#include <string_view>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common/path.hpp"

#include "handlers/capio_close.hpp"
#include "handlers/capio_copy.hpp"
#include "handlers/capio_descriptor.hpp"
#include "handlers/capio_directory.hpp"
#include "handlers/capio_metadata.hpp"
#include "handlers/capio_open.hpp"
#include "handlers/capio_process.hpp"
#include "handlers/capio_read.hpp"
#include "handlers/capio_seek.hpp"
#include "handlers/capio_stat.hpp"
#include "handlers/capio_write.hpp"
#include "utils/client_requests.hpp"
#include "utils/common.hpp"
#include "utils/path_resolver.hpp"
#include "utils/process_state.hpp"
#include "utils/thread_context.hpp"

#include "Platform.hpp"
#include "libcapio.hpp"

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

/// The absolute path of @p path if CAPIO handles it, nothing otherwise
std::optional<std::string> capio_path(const std::filesystem::path &path, const int dirfd) {
    if (!connected || path.empty()) {
        return {};
    }
    std::filesystem::path absolute = path;
    if (path.is_relative()) {
        if (dirfd != AT_FDCWD) {
            const auto directory = fd_table->findPath(dirfd);
            const auto known     = directory ? directory : Platform::descriptor_path(dirfd);
            if (!known) {
                return {};
            }
            absolute = std::filesystem::path(*known) / path;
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

void connect() {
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

long disconnect() {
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

void release() {
    const std::lock_guard lock(*client_mutex);
    delete ended;
    ended = nullptr;
}

/**
 * Run @p handler as the client of the process: what the hook of CAPIO's interception library does
 * around an intercepted call. CAPIO_TO_KERNEL while the process is not a client
 */
template <typename Handler> CPResult_t guarded(const Handler handler) {
    if (!connected) {
        return CAPIO_TO_KERNEL;
    }
    const std::lock_guard lock(*client_mutex);
    use_client();
    // The child of a fork becomes a client at its first call
    if (ThreadContext::isCreatingProcess()) {
        ThreadContext::settle(true, false);
        client = thread_context;
    }
    try {
        return handler();
    } catch (const CapioUnimplementedException &error) {
        throw CapioUnsupportedError(error.what());
    }
}

std::optional<std::string> fd_path(const int fd) {
    if (!connected || !fd_table->isFile(fd)) {
        return {};
    }
    return fd_table->findPath(fd);
}

void flush() {
    const std::lock_guard lock(*client_mutex);
    if (connected && !ThreadContext::isCreatingProcess()) {
        use_client();
        cache->flushWrites();
    }
}

void fork_prepare() {
    if (connected) {
        const std::lock_guard lock(*client_mutex);
        use_client();
        cache->flushWrites(); // the child must find what this process wrote
        ThreadContext::noteClone(0);
        announces_child = true;
    }
}

void fork_parent(const int child) {
    if (announces_child) {
        const std::lock_guard lock(*client_mutex);
        use_client();
        announces_child = false;
        ThreadContext::cloneParent(child); // does nothing for a fork that failed
    }
}

void fork_child() {
    // The lock may be held by a thread that the child does not have: it is left as it is
    static_cast<void>(client_mutex.release());
    client_mutex = std::make_unique<std::mutex>();
    if (connected) {
        use_client();
        ThreadContext::deferSetup(announces_child);
    }
    announces_child = false;
}

/// The handlers of CAPIO, with the arguments that its syscall adapter gives them
const CapioClient CLIENT = [] {
    using std::string_view;
    CapioClient c{};
    c.in_memory    = MEMORY_MODE(true) FS_MODE(false);
    c.connect      = connect;
    c.disconnect   = disconnect;
    c.release      = release;
    c.capio_dir    = PathResolver::capioDir;
    c.capio_path   = capio_path;
    c.fd_path      = fd_path;
    c.flush        = flush;
    c.fork_prepare = fork_prepare;
    c.fork_parent  = fork_parent;
    c.fork_child   = fork_child;

    // Descriptors
    c.openat = [](int dirfd, const char *path, int flags, mode_t mode) {
        return guarded([&] { return CapioOpen::openAt(dirfd, string_view(path), flags, mode); });
    };
    c.close       = [](int fd) { return guarded([&] { return CapioClose::close(fd); }); };
    c.close_range = [](unsigned first, unsigned last, unsigned flags) {
        return guarded([&] { return CapioClose::closeRange(first, last, flags); });
    };
    c.dup  = [](int fd) { return guarded([&] { return CapioDescriptor::dup(fd); }); };
    c.dup3 = [](int fd, int fd2, int flags) {
        return guarded([&] { return CapioDescriptor::dupOnto(fd, fd2, flags, true); });
    };
    c.fcntl = [](int fd, int cmd, long arg) {
        return guarded([&] { return CapioDescriptor::fcntl(fd, cmd, arg); });
    };
    c.ioctl = [](int fd, unsigned long request, long arg) {
        return guarded([&] { return CapioProcess::ioctl(fd, request, arg); });
    };
    c.lseek = [](int fd, off_t offset, int whence) {
        return guarded([&] { return CapioSeek::lseek(fd, offset, whence); });
    };

    // Data
    c.read = [](int fd, void *buffer, size_t count) {
        return guarded([&] { return CapioRead::read(fd, buffer, static_cast<off64_t>(count)); });
    };
    c.pread = [](int fd, size_t count, off_t offset) {
        return guarded([&] { return CapioRead::pread(fd, static_cast<off64_t>(count), offset); });
    };
    c.readv = [](int fd, const iovec *vectors, int count) {
        return guarded([&] { return CapioRead::readv(fd, vectors, count); });
    };
    c.preadv = [](int fd, const iovec *vectors, int count, off_t offset) {
        return guarded([&] { return CapioRead::preadv(fd, vectors, count, offset); });
    };
    c.write = [](int fd, const void *buffer, size_t count) {
        return guarded([&] { return CapioWrite::write(fd, buffer, static_cast<off64_t>(count)); });
    };
    c.writev = [](int fd, const iovec *vectors, int count) {
        return guarded([&] { return CapioWrite::writev(fd, vectors, count); });
    };
    c.sync_file_range = [](int fd) {
        return guarded([&] { return CapioProcess::syncFileRange(fd); });
    };
    c.copy_file_range = [](int in, loff_t *in_offset, int out, loff_t *out_offset, size_t count,
                           unsigned flags) {
        return guarded(
            [&] { return CapioCopy::copyFileRange(in, in_offset, out, out_offset, count, flags); });
    };
    c.sendfile = [](int out, int in, const loff_t *offset, size_t count) {
        return guarded([&] { return CapioCopy::sendfile(out, in, offset, count); });
    };
    c.splice = [](int in, const loff_t *in_offset, int out, size_t count) {
        return guarded([&] { return CapioCopy::splice(in, in_offset, out, count); });
    };

    // Metadata
    c.fstatat = [](int dirfd, const char *path, struct stat *info, int flags) {
        return guarded([&] { return CapioStat::fstatat(dirfd, path, info, flags); });
    };
    c.fstat = [](int fd, struct stat *info) {
        return guarded([&] { return CapioStat::fstat(fd, info); });
    };
    c.statx = [](int dirfd, const char *path, int flags, unsigned mask, struct statx *info) {
        return guarded(
            [&] { return CapioStat::statx(dirfd, path, flags, static_cast<int>(mask), info); });
    };
    c.fstatfs = [](int fd, struct statfs *info) {
        return guarded([&] { return CapioStat::fstatfs(fd, info); });
    };
    c.faccessat = [](int dirfd, const char *path, mode_t mode) {
        return guarded([&] { return CapioStat::faccessat(dirfd, string_view(path), mode, 0); });
    };
    c.fchmodat = [](int dirfd, const char *path, mode_t mode) {
        return guarded([&] { return CapioMetadata::fchmodat(dirfd, path, mode); });
    };
    c.fchmod = [](int fd, mode_t mode) {
        return guarded([&] { return CapioMetadata::fchmod(fd, mode); });
    };
    c.fchownat = [](int dirfd, const char *path, uid_t uid, gid_t gid, int flags) {
        return guarded([&] { return CapioMetadata::fchownat(dirfd, path, uid, gid, flags); });
    };
    c.fchown = [](int fd, uid_t uid, gid_t gid) {
        return guarded([&] { return CapioMetadata::fchown(fd, uid, gid); });
    };
    c.getxattr = [](const char *path, bool follow_symlinks) {
        return guarded([&] {
            return follow_symlinks ? CapioMetadata::getxattr(path) : CapioMetadata::lgetxattr(path);
        });
    };
    c.fgetxattr = [](int fd, const char *name) {
        return guarded([&] { return CapioMetadata::fgetxattr(fd, string_view(name)); });
    };
    c.flistxattr = [](int fd) { return guarded([&] { return CapioMetadata::flistxattr(fd); }); };

    // Directories
    c.mkdirat = [](int dirfd, const char *path, mode_t mode) {
        return guarded([&] { return CapioDirectory::mkdirAt(dirfd, string_view(path), mode); });
    };
    c.unlinkat = [](int dirfd, const char *path, int flags) {
        return guarded([&] { return CapioDirectory::unlinkAt(dirfd, string_view(path), flags); });
    };
    c.renameat2 = [](int from_dir, const char *from, int to_dir, const char *to, unsigned flags) {
        return guarded(
            [&] { return CapioDirectory::renameAt2(from_dir, from, to_dir, to, flags); });
    };
    c.getdents64 = [](int fd, linux_dirent64 *buffer, size_t size) {
        return guarded(
            [&] { return CapioDirectory::getdents64(fd, buffer, static_cast<off64_t>(size)); });
    };
    c.chdir = [](const char *path) {
        return guarded([&] { return CapioDirectory::chdir(string_view(path)); });
    };
    c.fchdir = [](int fd) { return guarded([&] { return CapioDirectory::fchdir(fd); }); };
    c.getcwd = [](char *buffer, size_t size) {
        return guarded([&] { return CapioDirectory::getcwd(buffer, size); });
    };

    // Process
    c.umask  = [](mode_t mask) { return guarded([&] { return CapioProcess::umask(mask); }); };
    c.execve = [] { return guarded([] { return CapioProcess::execve(); }); };
    return c;
}();

} // namespace

extern "C" __attribute__((visibility("default"))) const CapioClient *pycapio_client() {
    return &CLIENT;
}
