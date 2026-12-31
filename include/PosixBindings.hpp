#ifndef PYCAPIO_POSIX_BINDINGS_HPP
#define PYCAPIO_POSIX_BINDINGS_HPP

#include <map>
#include <string>
#include <variant>

#include <pybind11/pybind11.h>
#include <sys/stat.h>

struct statfs;

/**
 * @brief Operating-system differences kept in PyCAPIO's Python bindings.
 *
 * Implemented separately in @c src/platform/linux.cpp and @c src/platform/macos.cpp so no caller
 * needs platform conditionals.
 */
class OsSystem {
  public:
    /// @brief Extra @c os.stat_result fields that Python exposes on the current system only.
    /// @param info Metadata populated by @c stat / @c fstat.
    /// @return Mapping of field name to value (empty on Linux).
    static std::map<std::string, std::variant<long, double>>
    own_stat_fields(const struct stat &info);

    /// @brief Maximum filename length reported by @c pycapio_fstatfs on the current system.
    /// @param info Filesystem metadata populated by @c fstatfs.
    /// @return Maximum filename length in bytes.
    static long name_max(const struct statfs &info);
};

/**
 * @brief Add to the module a @c pycapio_* function for each system call that CAPIO handles.
 *
 * The functions follow their namesakes of Python's @c os module: they take the same arguments,
 * return the same types and raise @c OSError. Called on a path or a descriptor that is not of
 * CAPIO, they do what the kernel does.
 *
 * @param m Module to add the functions to.
 */
void register_posix_bindings(pybind11::module_ &m);

#endif // PYCAPIO_POSIX_BINDINGS_HPP
