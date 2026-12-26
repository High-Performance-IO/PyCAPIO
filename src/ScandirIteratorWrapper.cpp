#include "ScandirIteratorWrapper.hpp"

#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <pybind11/pybind11.h>
#include <sys/stat.h>

#include "common/dirent.hpp"

#include "PyCapioException.hpp"
#include "libcapio.hpp"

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
    return libcapio_stat(path(), &info, follow_symlinks ? 0 : AT_SYMLINK_NOFOLLOW) == 0 &&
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
    if (!libcapio_is_initialized()) {
        throw PyCapioException("libcapio not initialized");
    }

    file_descriptor = libcapio_open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (file_descriptor < 0) {
        throw CapioOsError(-file_descriptor, path);
    }
}

ScandirIteratorWrapper::~ScandirIteratorWrapper() { close(); }

CapioDirEntry ScandirIteratorWrapper::next() {
    while (file_descriptor >= 0) {
        if (position >= buffer.size()) {
            buffer.resize(64 * sizeof(linux_dirent64));
            const long bytes = libcapio_getdents(file_descriptor, buffer.data(), buffer.size());
            buffer.resize(bytes > 0 ? bytes : 0);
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
            return {path, std::move(name), entry->d_ino, entry->d_type};
        }
    }
    throw pybind11::stop_iteration();
}

ScandirIteratorWrapper &ScandirIteratorWrapper::iter() { return *this; }

void ScandirIteratorWrapper::close() {
    if (file_descriptor >= 0) {
        libcapio_close(file_descriptor);
        file_descriptor = -1;
    }
}
