#ifndef PYCAPIO_OS_SYSTEM_HPP
#define PYCAPIO_OS_SYSTEM_HPP

#include <map>
#include <string>
#include <variant>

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

#endif // PYCAPIO_OS_SYSTEM_HPP
