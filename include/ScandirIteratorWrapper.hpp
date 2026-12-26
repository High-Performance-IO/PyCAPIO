#ifndef LIBCAPIO_SCANDIR_ITERATOR_WRAPPER_HPP
#define LIBCAPIO_SCANDIR_ITERATOR_WRAPPER_HPP

#include <cstdint>
#include <filesystem>
#include <string>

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
    [[nodiscard]] std::string name() const;

    /// @brief Full path of the entry (base path joined with the name).
    [[nodiscard]] std::string path() const;

    /// @brief Inode number of the entry.
    [[nodiscard]] uint64_t inode() const;

    /// @brief Return @c true if the entry is a directory.
    /// @param follow_symlinks Follow symbolic links when resolving the type.
    [[nodiscard]] bool is_dir(bool follow_symlinks = true) const;

    /// @brief Return @c true if the entry is a regular file.
    /// @param follow_symlinks Follow symbolic links when resolving the type.
    [[nodiscard]] bool is_file(bool follow_symlinks = true) const;

    /// @brief Return @c true if the entry is a symbolic link.
    [[nodiscard]] bool is_symlink() const;
};

/**
 * @brief Iterator over the contents of a CAPIO directory.
 *
 * Implements the Python iterator and context-manager protocols, yielding
 * @ref CapioDirEntry objects. Exposed to Python as @c PyCapioScandirWrapper and
 * used by the @c scandir / @c listdir proxies.
 */
class ScandirIteratorWrapper {
    std::filesystem::path path;
    int file_descriptor = -1;
    std::string buffer;  ///< Records read from the directory
    size_t position = 0; ///< Next record in the buffer

  public:
    /// @brief Open @p path for scanning.
    explicit ScandirIteratorWrapper(const std::filesystem::path &path);

    /// @brief Close the underlying directory descriptor.
    ~ScandirIteratorWrapper();

    /// @brief Return the next entry, or raise @c StopIteration when exhausted.
    CapioDirEntry next();

    /// @brief Return @c *this so the object is its own iterator.
    ScandirIteratorWrapper &iter();

    /// @brief Release the directory descriptor early.
    void close();
};

#endif // LIBCAPIO_SCANDIR_ITERATOR_WRAPPER_HPP
