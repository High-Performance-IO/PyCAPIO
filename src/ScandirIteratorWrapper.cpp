#include "ScandirIteratorWrapper.hpp"

#include <cerrno>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma GCC visibility push(default)
#include <libcapio.hpp>
#pragma GCC visibility pop

#include "common/dirent.hpp"

#include "Errors.hpp"

// -----------------------------------------------------------------------------
// CapioDirEntry Implementation
// -----------------------------------------------------------------------------

CapioDirEntry::CapioDirEntry(const std::filesystem::path &base, std::string name,
                             const uint64_t ino, const unsigned char type)
    : base_path(base), name_(std::move(name)), ino_(ino), type_(type) {}

std::string CapioDirEntry::name() const { return name_; }

std::string CapioDirEntry::path() const { return (base_path / name_).string(); }

uint64_t CapioDirEntry::inode() const { return ino_; }

bool CapioDirEntry::has_type(const unsigned char type, const mode_t format,
                             const bool follow_symlinks) const {
    if (type_ != DT_UNKNOWN && (type_ != DT_LNK || !follow_symlinks)) {
        return type_ == type;
    }
    struct stat info{};
    const int flags = follow_symlinks ? 0 : AT_SYMLINK_NOFOLLOW;
    return CapioClient::fstatAt(AT_FDCWD, path().c_str(), &info, flags) == 0 &&
           (info.st_mode & S_IFMT) == format;
}

bool CapioDirEntry::is_dir(const bool follow_symlinks) const {
    return has_type(DT_DIR, S_IFDIR, follow_symlinks);
}

bool CapioDirEntry::is_file(const bool follow_symlinks) const {
    return has_type(DT_REG, S_IFREG, follow_symlinks);
}

bool CapioDirEntry::is_symlink() const { return has_type(DT_LNK, S_IFLNK, false); }

// -----------------------------------------------------------------------------
// ScandirIteratorWrapper Implementation
// -----------------------------------------------------------------------------

ScandirIteratorWrapper::ScandirIteratorWrapper(const std::filesystem::path &path) : path(path) {
    if (!CapioClient::isConnected()) {
        throw PyCapioException("libcapio not initialized");
    }

    const long fd = CapioClient::openAt(AT_FDCWD, path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        throw CapioOsError(static_cast<int>(-fd), path);
    }
    file_descriptor = static_cast<int>(fd);
}

ScandirIteratorWrapper::~ScandirIteratorWrapper() { close(); }

std::optional<CapioDirEntry> ScandirIteratorWrapper::next_from_dir() {
    while (dir_ != nullptr) {
        errno        = 0;
        dirent *item = ::readdir(dir_);
        if (item == nullptr) {
            const int error = errno;
            if (error != 0) {
                throw CapioOsError(error, path);
            }
            close();
            return std::nullopt;
        }
        if (std::string name = item->d_name; name != "." && name != "..") {
            return CapioDirEntry{path, std::move(name), static_cast<uint64_t>(item->d_ino),
                                 item->d_type};
        }
    }
    return std::nullopt;
}

std::optional<CapioDirEntry> ScandirIteratorWrapper::next() {
    if (dir_ != nullptr) {
        return next_from_dir();
    }
    while (file_descriptor >= 0) {
        if (position >= buffer.size()) {
            buffer.resize(64 * sizeof(linux_dirent64));
            const long bytes = CapioClient::getdents64(file_descriptor, buffer.data(),
                                                       static_cast<unsigned>(buffer.size()));
            if (bytes == -ENOSYS) {
                buffer.clear();
                position = 0;
                // Keep file_descriptor owned by CapioClient::close so FS descriptors notify CAPIO
                const int dup_fd = ::dup(file_descriptor);
                if (dup_fd < 0) {
                    throw CapioOsError(errno, path);
                }
                dir_ = ::fdopendir(dup_fd);
                if (dir_ == nullptr) {
                    const int error = errno;
                    ::close(dup_fd);
                    throw CapioOsError(error, path);
                }
                return next_from_dir();
            }
            buffer.resize(bytes > 0 ? static_cast<size_t>(bytes) : 0);
            position = 0;
            if (bytes < 0) {
                throw CapioOsError(static_cast<int>(-bytes), path);
            }
            if (bytes == 0) {
                close();
                break;
            }
        }
        // The records of the kernel are shorter than the structure: read only their fields
        const auto *entry = reinterpret_cast<const linux_dirent64 *>(buffer.data() + position);
        position += entry->d_reclen;
        if (std::string name = entry->d_name; name != "." && name != "..") {
            return CapioDirEntry{path, std::move(name), entry->d_ino, entry->d_type};
        }
    }
    return std::nullopt;
}

ScandirIteratorWrapper &ScandirIteratorWrapper::iter() { return *this; }

void ScandirIteratorWrapper::close() {
    if (dir_ != nullptr) {
        ::closedir(dir_);
        dir_ = nullptr;
    }
    if (file_descriptor >= 0) {
        CapioClient::close(file_descriptor);
        file_descriptor = -1;
    }
}
