/* ---------------------------------------------------------------------------
   Enslaved Enhanced - hook and patching primitives
   ---------------------------------------------------------------------------
   Deliberately limited to the techniques that cannot corrupt a running game:

     - `PatchIat`   replaces one entry of a module's import table. The target
                    function is untouched, so the original stays callable
                    through the pointer the call returns.
     - `PatchVtable` replaces one slot of a COM vtable, the same idea applied
                    to Direct3D's interfaces.
     - `Write`      writes a value into the game's memory, lifting page
                    protection for the write.

     - `InstallJmpHook` overwrites the first bytes of a function with a jump and
                    hands back a callable copy of what it moved. There is no
                    length decoder behind it: the caller says how many bytes to
                    move and has to have checked that they are position
                    independent. Use it only for a function whose first
                    instructions have been read and verified.

   Every function in here is meant to be called once, early, on the loader's
   own thread - not from a render callback.
   --------------------------------------------------------------------------- */
#ifndef EE_CORE_HOOK_H
#define EE_CORE_HOOK_H

#include <windows.h>
#include <stdint.h>
#include <stddef.h>

namespace hook {

/* Replaces the import-table entry for `functionName`, imported by the module
   at `moduleBase` from `importedDll`, with `replacement`.

   Returns the address that was there before, which the caller must keep and
   use to reach the real function, or nullptr when the import was not found.

   Installing the same `replacement` twice is harmless and returns the same
   address as the first call: swaps are recorded, so a second caller cannot end
   up calling itself. `importedDll` is matched case-insensitively and may
   include ".dll" or not. */
void* PatchIat(uintptr_t moduleBase, const char* importedDll,
               const char* functionName, void* replacement);

/* The address currently in the import-table entry, or nullptr. */
void* ReadIat(uintptr_t moduleBase, const char* importedDll,
              const char* functionName);

/* The same operation for a *delay-loaded* import. The game's D3D10 and DXGI
   imports are delay-loaded, so they never appear in the regular import
   directory that PatchIat walks. This returns the real function resolved from
   the DLL (loading it if necessary), not the delay-load thunk that was in the
   slot, because the caller needs something it can call. */
void* PatchDelayIat(uintptr_t moduleBase, const char* importedDll,
                    const char* functionName, void* replacement);

/* The same two operations for an import that has no name, selected by ordinal.
   XInput is imported that way in this build. */
void* PatchIatOrdinal(uintptr_t moduleBase, const char* importedDll,
                      unsigned ordinal, void* replacement);
void* ReadIatOrdinal(uintptr_t moduleBase, const char* importedDll,
                     unsigned ordinal);

/* Swaps one entry of a COM vtable. Returns the previous entry, or nullptr if
   the arguments are not usable.

   The vtable is shared by every instance of the class, so this hooks them all.
   Several plugins may want the same slot and the game may create the same class
   repeatedly: a swap is only ever performed once per slot and per replacement,
   and each replacement is handed the address it must call. Without that, two
   plugins hooking one slot end up calling each other. */
void* PatchVtable(void** vtable, int index, void* replacement);

/* Writes bytes into this process, lifting page protection for the duration of
   the write. Returns false if the memory could not be made writable. */
bool WriteBytes(void* address, const void* bytes, size_t length);

/* Overwrites the first `length` bytes of `target` with a jump to `replacement`
   and returns a copy of those bytes, followed by a jump back into `target` -
   call the returned pointer to run the original function.

   `length` is supplied by the caller and must cover whole instructions that can
   be moved to another address unchanged: no relative branch, no relative call,
   nothing that depends on its own address. This helper deliberately does not
   decode x86, so it cannot tell the caller that `length` is wrong. The caller
   must have checked the bytes it is asking to move, and must pass at least 5.

   Returns nullptr when the memory could not be allocated or written; in that
   case the target is left untouched. */
void* InstallJmpHook(void* target, void* replacement, size_t length);

/* Writes a single value, for example a float or an int, into memory. */
template <typename T>
bool Write(uintptr_t address, const T& value) {
    return WriteBytes((void*)address, &value, sizeof(T));
}

} // namespace hook

#endif /* EE_CORE_HOOK_H */
