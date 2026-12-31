#ifndef PYCAPIO_ERRORS_HPP
#define PYCAPIO_ERRORS_HPP

#include <exception>
#include <string>

/**
 * @brief A failed CAPIO call, raised in Python as the matching subclass of @c OSError.
 */
class CapioOsError final : public std::exception {
    int _code;
    std::string _path;
    std::string _message;

  public:
    /// @brief Construct from an error code.
    /// @param code Positive @c errno value.
    /// @param path Path the call was about, empty if none.
    explicit CapioOsError(int code, std::string path = "");

    /// @brief The @c errno value.
    /// @return Positive error number.
    [[nodiscard]] int code() const noexcept;

    /// @brief The path the call was about, empty if none.
    /// @return Path associated with the error, or an empty string.
    [[nodiscard]] const std::string &path() const noexcept;

    /// @brief Description of the error code.
    /// @return Null-terminated human-readable error message.
    [[nodiscard]] const char *what() const noexcept override;
};

/**
 * @brief Exception type raised by the PyCAPIO native layer.
 *
 * Carries an error message and, when constructed, captures the current Python
 * call stack to make failures that originate inside intercepted I/O easier to
 * diagnose. Surfaced to Python as @c PyCAPIOException.
 */
class PyCapioException : public std::exception {
    std::string _message;

    /// @brief Capture a textual snapshot of the active Python call stack.
    /// @return Formatted Python stack trace.
    static std::string capture_python_stack();

  public:
    /// @brief Construct with a human-readable error message.
    /// @param error_message Description of what went wrong.
    explicit PyCapioException(const std::string &error_message);

    /// @brief Return the stored error message.
    /// @return Null-terminated message including the captured Python stack.
    [[nodiscard]] const char *what() const noexcept override;
};

#endif // PYCAPIO_ERRORS_HPP
