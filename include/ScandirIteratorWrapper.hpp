#ifndef PYCAPIO_SCANDIR_ITERATOR_WRAPPER_HPP
#define PYCAPIO_SCANDIR_ITERATOR_WRAPPER_HPP

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#include <dirent.h>
#include <sys/types.h>

/**
 * @brief A single entry produced while scanning a CAPIO directory.
 *
 * Mirrors the relevant parts of Python's @c os.DirEntry. Exposed to Python as
 * @c DirEntry and yielded by @c PyCapioScandirWrapper.
 */
class CapioDirEntry {
    std::filesystem::path base_path;
    std::string name_;
    uint64_t ino_;
    unsigned char type_;

    /// @brief Whether the entry has the file type @p format (@c S_IF*).
    /// @param type Expected directory entry type (@c DT_*).
    /// @param format Expected @c st_mode file-type mask (@c S_IF*).
    /// @param follow_symlinks Follow symbolic links when falling back to @c stat.
    /// @return @c true if the entry matches the requested file type.
    [[nodiscard]] bool has_type(unsigned char type, mode_t format, bool follow_symlinks) const;

  public:
    /// @brief Construct from a directory base path and the fields of a directory record.
    /// @param base Directory that contains the entry.
    /// @param name Name of the entry.
    /// @param ino  Inode number.
    /// @param type Type of the entry (@c DT_*).
    CapioDirEntry(const std::filesystem::path &base, std::string name, uint64_t ino,
                  unsigned char type);

    /// @brief Entry name (final path component).
    /// @return Entry filename.
    [[nodiscard]] std::string name() const;

    /// @brief Full path of the entry (base path joined with the name).
    /// @return Directory path joined with the entry name.
    [[nodiscard]] std::string path() const;

    /// @brief Inode number of the entry.
    /// @return 64-bit inode number.
    [[nodiscard]] uint64_t inode() const;

    /// @brief Return @c true if the entry is a directory.
    /// @param follow_symlinks Follow symbolic links when resolving the type.
    /// @return @c true if the entry is a directory.
    [[nodiscard]] bool is_dir(bool follow_symlinks = true) const;

    /// @brief Return @c true if the entry is a regular file.
    /// @param follow_symlinks Follow symbolic links when resolving the type.
    /// @return @c true if the entry is a regular file.
    [[nodiscard]] bool is_file(bool follow_symlinks = true) const;

    /// @brief Return @c true if the entry is a symbolic link.
    /// @return @c true if the entry is a symbolic link.
    [[nodiscard]] bool is_symlink() const;
};

/**
 * @brief Iterator over the contents of a CAPIO directory.
 *
 * Implements the native backing for @c PyCapioScandirWrapper and is used by the
 * @c scandir / @c listdir proxies. Reads entries via @c CapioClient::getdents64,
 * falling back to POSIX @c fdopendir / @c readdir when the host platform does
 * not provide @c getdents64 for kernel-backed directories.
 */
class ScandirIteratorWrapper {
    std::filesystem::path path;
    int file_descriptor = -1;
    DIR *dir_           = nullptr; ///< Fallback stream when getdents64 returns -ENOSYS
    std::string buffer;            ///< Records read from the directory
    size_t position = 0;           ///< Next record in the buffer

    /// @brief Read the next non-dot entry from @c dir_.
    /// @return Next entry, or @c std::nullopt when the directory stream ends.
    /// @throws CapioOsError If @c readdir fails.
    std::optional<CapioDirEntry> next_from_dir();

  public:
    /// @brief Open @p path for scanning.
    /// @param path Directory path to scan.
    /// @throws PyCapioException If CAPIO is not initialized.
    /// @throws CapioOsError If opening @p path fails.
    explicit ScandirIteratorWrapper(const std::filesystem::path &path);

    /// @brief Close the underlying directory descriptor and stream.
    ~ScandirIteratorWrapper();

    ScandirIteratorWrapper(const ScandirIteratorWrapper &)            = delete;
    ScandirIteratorWrapper &operator=(const ScandirIteratorWrapper &) = delete;

    /// @brief Return the next entry, or @c std::nullopt when exhausted.
    /// @return Next directory entry, or @c std::nullopt at end of directory.
    /// @throws CapioOsError If reading directory entries fails.
    std::optional<CapioDirEntry> next();

    /// @brief Return @c *this so the object is its own iterator.
    /// @return Reference to this iterator.
    ScandirIteratorWrapper &iter();

    /// @brief Release the directory descriptor and stream early.
    void close();
};

#endif // PYCAPIO_SCANDIR_ITERATOR_WRAPPER_HPP
