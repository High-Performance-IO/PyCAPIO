/**
 * @file libsyscall_intercept_hook_point.h
 * @brief Stand-in for the syscall_intercept header, used when building PyCAPIO.
 *
 * The classes of CAPIO's posix component include <libsyscall_intercept_hook_point.h>.
 * PyCAPIO calls the POSIX handlers directly and never hooks system calls, so it does not link
 * syscall_intercept: this header provides the symbols they use, with the same
 * semantics as the real library.
 */
#ifndef PYCAPIO_COMPAT_LIBSYSCALL_INTERCEPT_HOOK_POINT_H
#define PYCAPIO_COMPAT_LIBSYSCALL_INTERCEPT_HOOK_POINT_H

#include <cerrno>
#include <cstdarg>
#include <type_traits>

#include <sys/syscall.h>
#include <unistd.h>

#ifdef __APPLE__
#include "utils/kernel.hpp"
#endif

namespace pycapio::compat {

template <typename T> inline long syscall_arg(T value) {
    if constexpr (std::is_null_pointer_v<T>) {
        return 0;
    } else if constexpr (std::is_pointer_v<T>) {
        return reinterpret_cast<long>(value);
    } else {
        return static_cast<long>(value);
    }
}

/**
 * @brief Issue a raw system call.
 *
 * Like syscall_intercept's syscall_no_intercept(), and unlike glibc's syscall(), failures are
 * reported by returning the negated error code (-errno) instead of -1. The handlers make their
 * calls through Kernel: on macOS, the only call that reaches here is SYS_gettid, from the code of
 * CAPIO that the server shares, and the others fail with ENOSYS.
 */
template <typename... Args> inline long syscall_no_intercept(long syscall_number, Args... args) {
#ifdef __APPLE__
    static_cast<void>((syscall_arg(args), ...));
    return syscall_number == SYS_gettid ? Kernel::gettid() : -ENOSYS;
#else
    const long result = ::syscall(syscall_number, syscall_arg(args)...);
    return result == -1 ? -errno : result;
#endif
}

/// @brief The same, as the C variadic function that CALF's logger keeps a pointer to.
inline long syscall_no_intercept(long syscall_number, ...) {
    va_list list;
    va_start(list, syscall_number);
    long args[6];
    for (long &arg : args) {
        arg = va_arg(list, long);
    }
    va_end(list);
    return syscall_no_intercept(syscall_number, args[0], args[1], args[2], args[3], args[4],
                                args[5]);
}

} // namespace pycapio::compat

#define syscall_no_intercept pycapio::compat::syscall_no_intercept

/// @brief Error code of a raw system call result, or 0 if the call succeeded.
inline int syscall_error_code(const long result) {
    return (result < 0 && result >= -4095) ? static_cast<int>(-result) : 0;
}

#endif // PYCAPIO_COMPAT_LIBSYSCALL_INTERCEPT_HOOK_POINT_H
