/* ---------------------------------------------------------------------------
   Enslaved Enhanced - logger
   ---------------------------------------------------------------------------
   One text file per launch, next to the loader, plus a copy of every line to
   the debugger. The previous run is kept as "EnslavedEnhanced.log.previous.log"
   so that a crash report still has the run before it to compare against.

   Writes are synchronous and unbuffered: if the game dies, the last line is
   on disk. That is the whole point of the file.
   --------------------------------------------------------------------------- */
#ifndef EE_LOG_H
#define EE_LOG_H

#include <windows.h>
#include <stddef.h>

namespace eelog {

enum Level {
    kInfo  = 0,
    kWarn  = 1,
    kError = 2
};

/* Opens `path`, moving any existing file to `<path>.previous.log` first.
   Returns false if the file cannot be created; logging then goes to the
   debugger only. */
bool Open(const char* path);
void Close();

/* printf-style. A missing trailing newline is added. */
void Write(int level, const char* format, ...);

/* Dumps up to `maxBytes` bytes as hex, 16 per line. */
void WriteHex(int level, const char* label, const void* data, size_t maxBytes);

} // namespace eelog

#define EE_LOG_INFO(...)  ::eelog::Write(::eelog::kInfo,  __VA_ARGS__)
#define EE_LOG_WARN(...)  ::eelog::Write(::eelog::kWarn,  __VA_ARGS__)
#define EE_LOG_ERROR(...) ::eelog::Write(::eelog::kError, __VA_ARGS__)

#endif /* EE_LOG_H */
