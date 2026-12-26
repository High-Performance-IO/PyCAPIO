// CALF's syscall logger exists only on Linux, and its header is empty elsewhere. No system call is
// hooked on macOS, so the logger of the CAPIO server does.
#include "calf/StlLogger.h"

#ifndef SET_CALF_SYSCALL_HANDLER
#define SET_CALF_SYSCALL_HANDLER(handler)
#endif
