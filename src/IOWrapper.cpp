#include "IOWrapper.hpp"

#include <algorithm>
#include <cerrno>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

#pragma GCC visibility push(default)
#include <libcapio.hpp>
#pragma GCC visibility pop

#include "Errors.hpp"

namespace {

long checked(const long result) {
    if (result < 0) {
        throw CapioOsError(static_cast<int>(-result));
    }
    return result;
}

bool starts_character(const char byte) { return (static_cast<unsigned char>(byte) & 0xC0) != 0x80; }

} // namespace

template <IOMode Mode>
IOWrapper<Mode>::IOWrapper(const int fd, const uint64_t chunk_size)
    : _file_descriptor(fd), _chunk_size(std::max<uint64_t>(chunk_size, 1)),
      _access_mode(static_cast<int>(checked(CapioClient::fcntl(fd, F_GETFL))) & O_ACCMODE) {}

template <IOMode Mode> IOWrapper<Mode>::~IOWrapper() {
    try {
        close();
    } catch (...) { // a destructor cannot report it: close() does
    }
}

template <IOMode Mode> void IOWrapper<Mode>::check_open() const {
    if (_closed) {
        throw CapioOsError(EBADF);
    }
}

template <IOMode Mode> bool IOWrapper<Mode>::fill() {
    const size_t size = _buffer.size();
    _buffer.resize(size + _chunk_size);
    const long bytes = CapioClient::read(_file_descriptor, _buffer.data() + size, _chunk_size);
    _buffer.resize(size + std::max(bytes, 0L));
    return checked(bytes) > 0;
}

template <IOMode Mode> size_t IOWrapper<Mode>::length_of(const size_t size) const {
    if constexpr (Mode == IOMode::Binary) {
        return _buffer.size() >= size ? size : std::string::npos;
    } else {
        // The character after the last one tells that it is complete
        size_t characters = 0;
        for (size_t i = 0; i < _buffer.size(); ++i) {
            if (starts_character(_buffer[i]) && characters++ == size) {
                return i;
            }
        }
        return std::string::npos;
    }
}

template <IOMode Mode> std::string IOWrapper<Mode>::take(const size_t bytes) {
    std::string data = _buffer.substr(0, bytes);
    _buffer.erase(0, data.size());
    return data;
}

template <IOMode Mode> std::string IOWrapper<Mode>::read(const int64_t size) {
    const std::lock_guard lock(_mutex);
    check_open();
    if (size < 0) {
        while (fill()) {
        }
        return std::exchange(_buffer, {});
    }
    if constexpr (Mode == IOMode::Binary) {
        // Straight into the result: no copy for each chunk
        std::string data = take(size);
        size_t length    = data.size();
        data.resize(size);
        while (length < data.size()) {
            const long bytes =
                CapioClient::read(_file_descriptor, data.data() + length, data.size() - length);
            if (bytes <= 0) {
                data.resize(length);
                if (length == 0) {
                    checked(bytes);
                }
                break;
            }
            length += bytes;
        }
        return data;
    }
    size_t length = length_of(size);
    while (length == std::string::npos && fill()) {
        length = length_of(size);
    }
    return take(length);
}

template <IOMode Mode> std::string IOWrapper<Mode>::read_available(const size_t size) {
    const std::lock_guard lock(_mutex);
    check_open();
    if (_buffer.empty() && size > 0) {
        fill();
    }
    return take(size);
}

template <IOMode Mode> std::string IOWrapper<Mode>::read_line() {
    size_t searched = 0;
    while (true) {
        if (const auto end = _buffer.find('\n', searched); end != std::string::npos) {
            return take(end + 1);
        }
        searched = _buffer.size();
        if (!fill()) {
            return std::exchange(_buffer, {});
        }
    }
}

template <IOMode Mode> std::string IOWrapper<Mode>::readline() {
    const std::lock_guard lock(_mutex);
    check_open();
    return read_line();
}

template <IOMode Mode> std::vector<std::string> IOWrapper<Mode>::readlines() {
    const std::lock_guard lock(_mutex);
    check_open();
    std::vector<std::string> lines;
    for (std::string line = read_line(); !line.empty(); line = read_line()) {
        lines.push_back(std::move(line));
    }
    return lines;
}

template <IOMode Mode> void IOWrapper<Mode>::drop_buffer() {
    if (!_buffer.empty()) {
        checked(CapioClient::lseek(_file_descriptor, -static_cast<off_t>(_buffer.size()),
                                   SEEK_CUR));
        _buffer.clear();
    }
}

template <IOMode Mode> void IOWrapper<Mode>::write_all(const std::string &data) {
    drop_buffer();
    size_t written = 0;
    while (written < data.size()) {
        const long bytes = checked(
            CapioClient::write(_file_descriptor, data.data() + written, data.size() - written));
        if (bytes == 0) {
            throw CapioOsError(EIO);
        }
        written += bytes;
    }
}

template <IOMode Mode> int64_t IOWrapper<Mode>::write(const std::string &data) {
    const std::lock_guard lock(_mutex);
    check_open();
    write_all(data);
    return static_cast<int64_t>(data.size());
}

template <IOMode Mode> void IOWrapper<Mode>::writelines(const std::vector<std::string> &lines) {
    const std::lock_guard lock(_mutex);
    check_open();
    for (const auto &line : lines) {
        write_all(line);
    }
}

template <IOMode Mode> int IOWrapper<Mode>::fileno() const { return _file_descriptor; }

template <IOMode Mode> int64_t IOWrapper<Mode>::seek(const int64_t offset, const int whence) {
    const std::lock_guard lock(_mutex);
    check_open();
    drop_buffer();
    return checked(CapioClient::lseek(_file_descriptor, offset, whence));
}

template <IOMode Mode> int64_t IOWrapper<Mode>::tell() {
    const std::lock_guard lock(_mutex);
    check_open();
    return checked(CapioClient::lseek(_file_descriptor, 0, SEEK_CUR)) -
           static_cast<int64_t>(_buffer.size());
}

template <IOMode Mode> void IOWrapper<Mode>::flush() {
    const std::lock_guard lock(_mutex);
    check_open();
    CapioClient::flush();
}

template <IOMode Mode> void IOWrapper<Mode>::close() {
    const std::lock_guard lock(_mutex);
    if (!_closed) {
        _closed = true;
        _buffer.clear();
        checked(CapioClient::close(_file_descriptor));
    }
}

template <IOMode Mode> bool IOWrapper<Mode>::closed() const { return _closed; }

template <IOMode Mode> bool IOWrapper<Mode>::readable() const { return _access_mode != O_WRONLY; }

template <IOMode Mode> bool IOWrapper<Mode>::writable() const { return _access_mode != O_RDONLY; }

template class IOWrapper<IOMode::Text>;
template class IOWrapper<IOMode::Binary>;
