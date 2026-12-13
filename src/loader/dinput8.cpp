/* ---------------------------------------------------------------------------
   Enslaved Enhanced - dinput8 proxy loader
   ---------------------------------------------------------------------------
   Enslaved.exe imports exactly one function from dinput8.dll:
   DirectInput8Create. That makes dinput8.dll the cheapest possible entry
   point into the process - no renaming, no injection, no background program.

   This file is a forwarder and nothing else. It loads the real system DLL,
   forwards the call, and starts the loader on a thread of its own.

   The game's executable is never modified on disk. Delete this DLL and the
   patch is gone.

   Build target: 32-bit (x86). See tools\build\build.ps1.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <objbase.h>

/* Pinned rather than defaulted: the compiler's fallback prints a warning, and
   the value decides which DirectInput entry points dinput.h declares. We only
   want the one function the game imports. */
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include "loader/runtime.h"

namespace {

typedef HRESULT (WINAPI *DirectInput8CreateFn)(HINSTANCE, DWORD, REFIID,
                                               LPVOID*, LPUNKNOWN);

HMODULE              g_realDll = NULL;
DirectInput8CreateFn g_realCreate = NULL;
bool                 g_tried = false;

/* Loads %SystemRoot%\SysWOW64\dinput8.dll (System32 is redirected for a
   32-bit process) and resolves the one function we forward.

   Failure is cached as "not available" rather than retried: if the system DLL
   is missing, the game cannot use DirectInput anyway, and retrying on every
   call would add a file-system hit to the game's startup for no reason. */
bool EnsureRealDll() {
    if (g_realCreate) {
        return true;
    }
    if (g_tried) {
        return false;
    }
    g_tried = true;

    char directory[MAX_PATH];
    const UINT length = GetSystemDirectoryA(directory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return false;
    }
    strcat_s(directory, MAX_PATH, "\\dinput8.dll");

    HMODULE real = LoadLibraryA(directory);
    if (!real) {
        return false;
    }

    DirectInput8CreateFn create =
        (DirectInput8CreateFn)GetProcAddress(real, "DirectInput8Create");
    if (!create) {
        FreeLibrary(real);
        return false;
    }

    g_realDll = real;
    g_realCreate = create;
    return true;
}

} // namespace

/* The export the game imports. Signature is the documented one; the calling
   convention must stay __stdcall, otherwise the caller and callee disagree
   about who cleans the stack. */
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE instance, DWORD version,
                                             REFIID iid, LPVOID* out,
                                             LPUNKNOWN outer) {
    if (!EnsureRealDll()) {
        return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    }
    return g_realCreate(instance, version, iid, out, outer);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;

    if (reason == DLL_PROCESS_ATTACH) {
        /* Nothing but a thread: the loader lock is held here, and opening
           files or loading plugins while holding it is how a proxy DLL
           deadlocks a game. */
        DisableThreadLibraryCalls(instance);
        ee::StartRuntime(instance);
    }

    /* DELIBERATE: the real dinput8.dll is not freed on detach. The process is
       ending, the operating system unmaps everything anyway, and calling
       FreeLibrary from DllMain is a documented way to crash. */
    return TRUE;
}
