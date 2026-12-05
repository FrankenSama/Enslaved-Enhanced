#pragma once

#include <windows.h>

namespace ee {

/* Starts the loader's own work on a separate thread and returns immediately.
   Called from DllMain, so it does nothing except create that thread: the
   loader lock must not be held while we open files or load plugins. */
void StartRuntime(HMODULE self);

} // namespace ee
