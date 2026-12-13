#include "core/hook.h"

#include <string.h>

#include "core/pe.h"

namespace hook {
namespace {

bool DllNamesMatch(const char* a, const char* b) {
    if (!a || !b) {
        return false;
    }
    // "d3d9" and "d3d9.dll" both match "D3D9.DLL".
    size_t lengthA = strlen(a);
    size_t lengthB = strlen(b);
    if (lengthA > 4 && _stricmp(a + lengthA - 4, ".dll") == 0) {
        lengthA -= 4;
    }
    if (lengthB > 4 && _stricmp(b + lengthB - 4, ".dll") == 0) {
        lengthB -= 4;
    }
    if (lengthA != lengthB) {
        return false;
    }
    return _strnicmp(a, b, lengthA) == 0;
}

/* Walks the module's import descriptors and returns a pointer to the IAT slot
   for `functionName`, or nullptr.

   Names come from the OriginalFirstThunk array. When a binary was loaded with
   pre-bound imports that array can be absent, in which case nothing can be
   matched by name and this reports failure rather than guessing. */
IMAGE_THUNK_DATA32* FindIatSlot(uintptr_t moduleBase, const char* importedDll,
                                const char* functionName) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(moduleBase);
    if (!nt) {
        return nullptr;
    }

    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress || !directory.Size) {
        return nullptr;
    }

    IMAGE_IMPORT_DESCRIPTOR* descriptor =
        (IMAGE_IMPORT_DESCRIPTOR*)(moduleBase + directory.VirtualAddress);
    const DWORD descriptorCount =
        directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);

    for (DWORD i = 0; i < descriptorCount && descriptor->Name;
         ++i, ++descriptor) {
        const char* dllName = (const char*)(moduleBase + descriptor->Name);
        if (!DllNamesMatch(dllName, importedDll)) {
            continue;
        }
        if (!descriptor->OriginalFirstThunk) {
            return nullptr;
        }

        IMAGE_THUNK_DATA32* name =
            (IMAGE_THUNK_DATA32*)(moduleBase + descriptor->OriginalFirstThunk);
        IMAGE_THUNK_DATA32* slot =
            (IMAGE_THUNK_DATA32*)(moduleBase + descriptor->FirstThunk);

        for (; name->u1.AddressOfData; ++name, ++slot) {
            if (name->u1.Ordinal & IMAGE_ORDINAL_FLAG32) {
                continue;   // imported by ordinal, no name to compare
            }
            const IMAGE_IMPORT_BY_NAME* imported =
                (const IMAGE_IMPORT_BY_NAME*)(moduleBase + name->u1.AddressOfData);
            if (strcmp((const char*)imported->Name, functionName) == 0) {
                return slot;
            }
        }
        return nullptr;   // right dll, wrong function
    }
    return nullptr;
}

/* Same walk, for an import that has no name. XInput is imported by ordinal in
   this build (2 = XInputGetState, 3 = XInputSetState). */
IMAGE_THUNK_DATA32* FindIatSlotOrdinal(uintptr_t moduleBase, const char* importedDll,
                                       unsigned ordinal) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(moduleBase);
    if (!nt) {
        return nullptr;
    }

    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress || !directory.Size) {
        return nullptr;
    }

    IMAGE_IMPORT_DESCRIPTOR* descriptor =
        (IMAGE_IMPORT_DESCRIPTOR*)(moduleBase + directory.VirtualAddress);
    const DWORD descriptorCount =
        directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);

    for (DWORD i = 0; i < descriptorCount && descriptor->Name;
         ++i, ++descriptor) {
        const char* dllName = (const char*)(moduleBase + descriptor->Name);
        if (!DllNamesMatch(dllName, importedDll)) {
            continue;
        }
        if (!descriptor->OriginalFirstThunk) {
            return nullptr;
        }

        IMAGE_THUNK_DATA32* name =
            (IMAGE_THUNK_DATA32*)(moduleBase + descriptor->OriginalFirstThunk);
        IMAGE_THUNK_DATA32* slot =
            (IMAGE_THUNK_DATA32*)(moduleBase + descriptor->FirstThunk);

        for (; name->u1.AddressOfData; ++name, ++slot) {
            if (!(name->u1.Ordinal & IMAGE_ORDINAL_FLAG32)) {
                continue;
            }
            if ((name->u1.Ordinal & 0xFFFF) == ordinal) {
                return slot;
            }
        }
        return nullptr;
    }
    return nullptr;
}

/* One record per swapped pointer, so that a swap is never performed twice.

   A COM vtable is shared by every object of its class, and the game creates
   those objects more than once. Two plugins can both want the same slot, and a
   plugin that installs its hook on every call will, the second time round, find
   the *other* plugin's detour sitting in the slot and mistake it for the
   original. Both detours then call each other and the game recurses to death in
   a way neither plugin can see. This registry is the fix for that: a
   replacement that is already installed is not installed again, and the caller
   is handed back the address it must call, which has not changed. */
struct Swap {
    uintptr_t* slot;        // address of the swapped pointer, 0 when free
    void*      replacement; // the hook installed there
    void*      next;        // what that hook must call
};

const int kMaxSwaps = 64;
Swap g_swaps[kMaxSwaps];

/* Short and uncontended: swaps are made on the loader thread and on the game's
   first Direct3D call, and must not interleave. */
volatile LONG g_swapSpin = 0;

void LockSwaps() {
    while (InterlockedExchange(&g_swapSpin, 1) != 0) {
        YieldProcessor();
    }
}

void UnlockSwaps() {
    InterlockedExchange(&g_swapSpin, 0);
}

bool WritePointer(uintptr_t* slot, uintptr_t value) {
    DWORD previousProtection = 0;
    if (!VirtualProtect(slot, sizeof(uintptr_t), PAGE_READWRITE,
                        &previousProtection)) {
        return false;
    }

    *slot = value;

    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(uintptr_t), previousProtection, &ignored);
    return true;
}

/* Puts `replacement` at the head of the chain rooted at `slot` and returns what
   it must call, or nullptr when it could not be installed. */
void* SwapIn(uintptr_t* slot, void* replacement) {
    if (!slot || !replacement) {
        return nullptr;
    }

    LockSwaps();

    for (int i = 0; i < kMaxSwaps; ++i) {
        if (g_swaps[i].slot == slot && g_swaps[i].replacement == replacement) {
            void* next = g_swaps[i].next;
            UnlockSwaps();
            return next;
        }
    }

    int freeIndex = -1;
    for (int i = 0; i < kMaxSwaps; ++i) {
        if (!g_swaps[i].slot) {
            freeIndex = i;
            break;
        }
    }
    if (freeIndex < 0) {
        UnlockSwaps();
        return nullptr;
    }

    void* next = (void*)*slot;
    if (!WritePointer(slot, (uintptr_t)replacement)) {
        UnlockSwaps();
        return nullptr;
    }

    g_swaps[freeIndex].slot = slot;
    g_swaps[freeIndex].replacement = replacement;
    g_swaps[freeIndex].next = next;

    UnlockSwaps();
    return next;
}

/* ---- delay-load imports ---------------------------------------------------
   A delay-loaded DLL has a second descriptor table; the fields are RVAs when
   the dlattrRva bit is set (the normal linker output) and already-relocated
   virtual addresses otherwise. The game's D3D10 and DXGI imports live here, not
   in the regular import directory. */
struct DelayLoadDescriptor {
    DWORD attributes;
    DWORD dllName;
    DWORD moduleHandle;
    DWORD importAddressTable;
    DWORD importNameTable;
    DWORD boundImportAddressTable;
    DWORD unloadInformationTable;
    DWORD timeDateStamp;
};

IMAGE_THUNK_DATA32* FindDelayIatSlot(uintptr_t moduleBase, const char* importedDll,
                                     const char* functionName) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(moduleBase);
    if (!nt) {
        return nullptr;
    }

    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (!directory.VirtualAddress || !directory.Size) {
        return nullptr;
    }

    DelayLoadDescriptor* descriptor =
        (DelayLoadDescriptor*)(moduleBase + directory.VirtualAddress);
    const DWORD descriptorCount =
        directory.Size / sizeof(DelayLoadDescriptor);

    for (DWORD i = 0; i < descriptorCount && descriptor->dllName;
         ++i, ++descriptor) {
        const bool rva = (descriptor->attributes & 0x1) != 0;   /* dlattrRva */
        const char* dllName = (const char*)(rva ? moduleBase + descriptor->dllName
                                                 : descriptor->dllName);
        if (!DllNamesMatch(dllName, importedDll)) {
            continue;
        }
        if (!descriptor->importNameTable || !descriptor->importAddressTable) {
            return nullptr;
        }

        IMAGE_THUNK_DATA32* name =
            (IMAGE_THUNK_DATA32*)(rva ? moduleBase + descriptor->importNameTable
                                      : descriptor->importNameTable);
        IMAGE_THUNK_DATA32* slot =
            (IMAGE_THUNK_DATA32*)(rva ? moduleBase + descriptor->importAddressTable
                                      : descriptor->importAddressTable);

        for (; name->u1.AddressOfData; ++name, ++slot) {
            if (name->u1.Ordinal & IMAGE_ORDINAL_FLAG32) {
                continue;
            }
            const IMAGE_IMPORT_BY_NAME* imported =
                (const IMAGE_IMPORT_BY_NAME*)(rva ? moduleBase + name->u1.AddressOfData
                                                  : name->u1.AddressOfData);
            if (strcmp((const char*)imported->Name, functionName) == 0) {
                return slot;
            }
        }
        return nullptr;
    }
    return nullptr;
}

} // namespace

void* PatchIat(uintptr_t moduleBase, const char* importedDll,
               const char* functionName, void* replacement) {
    IMAGE_THUNK_DATA32* slot = FindIatSlot(moduleBase, importedDll, functionName);
    if (!slot) {
        return nullptr;
    }
    return SwapIn((uintptr_t*)&slot->u1.Function, replacement);
}

void* PatchDelayIat(uintptr_t moduleBase, const char* importedDll,
                    const char* functionName, void* replacement) {
    IMAGE_THUNK_DATA32* slot =
        FindDelayIatSlot(moduleBase, importedDll, functionName);
    if (!slot) {
        return nullptr;
    }

    /* The slot holds a delay-load thunk, not the function. Resolve the real one
       so the caller can call it, and load the DLL if the game has not yet. */
    HMODULE module = GetModuleHandleA(importedDll);
    if (!module) {
        module = LoadLibraryA(importedDll);
    }
    if (!module) {
        return nullptr;
    }

    void* real = (void*)GetProcAddress(module, functionName);
    if (!real) {
        return nullptr;
    }

    void* next = SwapIn((uintptr_t*)&slot->u1.Function, replacement);
    if ((void*)slot->u1.Function != replacement) {
        return nullptr;
    }
    return next ? next : real;
}

void* ReadIat(uintptr_t moduleBase, const char* importedDll,
              const char* functionName) {
    IMAGE_THUNK_DATA32* slot = FindIatSlot(moduleBase, importedDll, functionName);
    return slot ? (void*)slot->u1.Function : nullptr;
}

void* PatchIatOrdinal(uintptr_t moduleBase, const char* importedDll,
                      unsigned ordinal, void* replacement) {
    IMAGE_THUNK_DATA32* slot =
        FindIatSlotOrdinal(moduleBase, importedDll, ordinal);
    if (!slot) {
        return nullptr;
    }
    return SwapIn((uintptr_t*)&slot->u1.Function, replacement);
}

void* ReadIatOrdinal(uintptr_t moduleBase, const char* importedDll,
                     unsigned ordinal) {
    IMAGE_THUNK_DATA32* slot =
        FindIatSlotOrdinal(moduleBase, importedDll, ordinal);
    return slot ? (void*)slot->u1.Function : nullptr;
}

void* PatchVtable(void** vtable, int index, void* replacement) {
    if (!vtable || index < 0) {
        return nullptr;
    }
    return SwapIn((uintptr_t*)&vtable[index], replacement);
}

bool WriteBytes(void* address, const void* bytes, size_t length) {
    if (!address || !bytes || length == 0) {
        return false;
    }

    DWORD previousProtection = 0;
    if (!VirtualProtect(address, length, PAGE_EXECUTE_READWRITE,
                        &previousProtection)) {
        return false;
    }

    memcpy(address, bytes, length);

    DWORD ignored = 0;
    VirtualProtect(address, length, previousProtection, &ignored);
    FlushInstructionCache(GetCurrentProcess(), address, length);
    return true;
}

void* InstallJmpHook(void* target, void* replacement, size_t length) {
    if (!target || !replacement || length < 5 || length > 64) {
        return nullptr;
    }

    unsigned char* origin = (unsigned char*)target;

    /* The trampoline is the moved bytes plus a jump back to the instruction
       after them. It is never freed: the game calls through it for the rest of
       the session. */
    unsigned char* trampoline = (unsigned char*)VirtualAlloc(
        nullptr, length + 8, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!trampoline) {
        return nullptr;
    }

    memcpy(trampoline, origin, length);

    trampoline[length] = 0xE9;
    const intptr_t backDelta =
        (intptr_t)(origin + length) - ((intptr_t)(trampoline + length) + 5);
    if (backDelta < INT32_MIN || backDelta > INT32_MAX) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return nullptr;
    }
    int32_t back = (int32_t)backDelta;
    memcpy(trampoline + length + 1, &back, sizeof(back));
    FlushInstructionCache(GetCurrentProcess(), trampoline, length + 5);

    unsigned char patch[64];
    memset(patch, 0x90, length);
    patch[0] = 0xE9;
    const intptr_t forwardDelta =
        (intptr_t)replacement - ((intptr_t)origin + 5);
    if (forwardDelta < INT32_MIN || forwardDelta > INT32_MAX) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return nullptr;
    }
    int32_t forward = (int32_t)forwardDelta;
    memcpy(patch + 1, &forward, sizeof(forward));

    if (!WriteBytes(origin, patch, length)) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return nullptr;
    }
    return trampoline;
}

} // namespace hook
