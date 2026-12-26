#ifndef LIBCAPIO_IOWRAPPER_HPP
#define LIBCAPIO_IOWRAPPER_HPP

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

/**
 * @brief Stream interpretation used by @ref IOWrapper.
 */
enum class IOMode {
    Text /**< Sizes count the characters of a UTF-8 @c str. */,
    Binary /**< Sizes count raw @c bytes. */
};

/**
 * @brief File-like wrapper around a CAPIO stream.
 *
 * Implements the Python file-object protocol (@c read, @c readline,
 * @c readlines, @c write, @c writelines, @c seek, @c tell, @c flush, @c close,
 * iteration and context-manager support) on top of a CAPIO file descriptor.
 *
 * The @ref IOMode template parameter selects the element type: Python gets
 * @c str from a @c Text wrapper, and @c bytes from a @c Binary one. The two
 * instantiations are exposed to Python as @c PyCapioTextIOWrapper and
 * @c PyCapioBinaryIOWrapper respectively.
 *
 * The methods run without the GIL, as a read may wait for the producer of the
 * file. Errors are reported with CapioOsError.
 *
 * @tparam Mode Stream interpretation, see @ref IOMode.
 */
template <IOMode Mode> class IOWrapper {
    const int _file_descriptor;
    const uint64_t _chunk_size;
    const int _access_mode; ///< O_RDONLY, O_WRONLY or O_RDWR
    std::string _buffer;    ///< Data read from the descriptor and not returned yet
    bool _closed = false;
    mutable std::mutex _mutex; ///< Taken without the GIL only

    /// Append a chunk of the file to the buffer. @return false at the end of the file
    bool fill();

    /// The bytes of the first @p size elements in the buffer, or npos if they are not all there
    [[nodiscard]] size_t length_of(size_t size) const;

    std::string take(size_t bytes);
    std::string read_line();
    void check_open() const;
    void write_all(const std::string &data);

    /// Move the descriptor back over the data that was read and not returned
    void drop_buffer();

  public:
    /// @brief Wrap an open descriptor, which the wrapper closes.
    /// @param fd Descriptor to wrap.
    /// @param chunk_size Bytes asked for at a time.
    explicit IOWrapper(int fd, uint64_t chunk_size = 16 * 1024);

    /// @brief Close the file, if it is still open.
    ~IOWrapper();

    IOWrapper(const IOWrapper &)            = delete;
    IOWrapper &operator=(const IOWrapper &) = delete;

    /// @brief Write @p data. @return the number of bytes written
    int64_t write(const std::string &data);

    /// @brief Write each element of @p lines.
    void writelines(const std::vector<std::string> &lines);

    /// @brief Read up to @p size elements, or up to the end of the file if negative.
    std::string read(int64_t size = -1);

    /// @brief Read up to @p size bytes, waiting for the first ones only. Empty at the end of the
    /// file.
    std::string read_available(size_t size);

    /// @brief Read a line, with its end. Empty at the end of the file.
    std::string readline();

    /// @brief Read the remaining lines.
    std::vector<std::string> readlines();

    /// @brief The CAPIO descriptor.
    [[nodiscard]] int fileno() const;

    /// @brief Move the offset of the file. @return the new one, in bytes
    int64_t seek(int64_t offset, int whence);

    /// @brief The offset of the file, in bytes.
    int64_t tell();

    /// @brief Send the server the data that is still in the cache.
    void flush();

    /// @brief Close the file.
    void close();

    /// @brief Whether the file is closed.
    [[nodiscard]] bool closed() const;

    /// @brief Whether the descriptor was opened to read.
    [[nodiscard]] bool readable() const;

    /// @brief Whether the descriptor was opened to write.
    [[nodiscard]] bool writable() const;
};

#endif // LIBCAPIO_IOWRAPPER_HPP
