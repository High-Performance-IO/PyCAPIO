#ifndef PYCAPIO_POSIX_BINDINGS_HPP
#define PYCAPIO_POSIX_BINDINGS_HPP

#include <pybind11/pybind11.h>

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
