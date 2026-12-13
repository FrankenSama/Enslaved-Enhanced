/* ---------------------------------------------------------------------------
   Enslaved Enhanced - DXVK / Vulkan interop probe
   ---------------------------------------------------------------------------
   Development tool. It changes nothing in the game's frame: every D3D9 call is
   passed straight through. The only Vulkan object it creates is a 64x64 image
   that is exported to an NT handle and destroyed before the probe returns.

   Why it exists
     The upscaler plan needs DXVK's D3D9/Vulkan interop path. Before writing a
     64-bit helper, this probe answers the highest-priority question from
     research/artifacts/upscalers_for_enslaved_enhanced.md section 13.4:

       Is `VK_KHR_external_memory_win32` / `VK_KHR_external_semaphore_win32`
       actually enabled on the VkDevice DXVK creates, and can this 32-bit
       process export and import shared images on it?

     It also records the sizes and limits that decide whether four native 4K
     scene textures fit in this 32-bit address space.

   What it prints
     - The ID3D9VkInteropDevice query result and the Vulkan instance, physical
       device and submission queue DXVK hands out.
     - The device extensions DXVK reports as supported, with the two external
       memory extensions called out explicitly.
     - Non-null vkGetDeviceProcAddr results for the external-memory and
       external-semaphore entry points. A null here is the stop condition.
     - External-format properties at 3840x2160 for the formats the upscaler
       would use, including whether they are importable/exportable.
     - A real export round trip: create an external image, allocate dedicated
       exportable memory, obtain an NT handle, close it, destroy the objects.
     - Process address-space headroom and the byte size of the proposed 4K
       textures.

   How it hooks
     `Direct3DCreate9` in the main module's import table, then
     `IDirect3D9::CreateDevice` in its vtable, exactly like the other probes.
     The interop device is queried only after the real CreateDevice returns.

   Installed as `dxvkprobe.asi`. Off unless the file is present. It is a
   diagnostic and is never staged by default.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <d3d9.h>
#include <psapi.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "core/hook.h"
#include "core/pe.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* ---- minimal Vulkan ABI ---------------------------------------------------
   The build does not depend on the Vulkan SDK, so only the surface this probe
   uses is declared. The rules that matter:
     - Enums and VkFlags are 32-bit.
     - Dispatchable handles (VkInstance, VkPhysicalDevice, VkDevice, VkQueue)
       are pointers.
     - Non-dispatchable handles (VkImage, VkDeviceMemory) are 64-bit even in a
       32-bit process.
     - Each structure's field order is Vulkan's, not a guess.                          */
typedef int32_t  VkResult;
typedef uint32_t VkFlags;
typedef uint32_t VkBool32;
typedef uint64_t VkDeviceSize;
typedef uint32_t VkStructureType;
typedef uint32_t VkFormat;
typedef uint32_t VkImageType;
typedef uint32_t VkImageTiling;
typedef uint32_t VkImageUsageFlags;
typedef uint32_t VkImageCreateFlags;
typedef uint32_t VkSharingMode;
typedef uint32_t VkSampleCountFlagBits;
typedef uint32_t VkImageLayout;
typedef uint32_t VkExternalMemoryHandleTypeFlagBits;
typedef uint32_t VkExternalMemoryHandleTypeFlags;
typedef uint32_t VkExternalMemoryFeatureFlags;
typedef uint32_t VkMemoryPropertyFlags;
typedef uint32_t VkMemoryHeapFlags;

typedef uint64_t VkImage;
typedef uint64_t VkDeviceMemory;

typedef struct VkInstance_T*       VkInstance;
typedef struct VkPhysicalDevice_T* VkPhysicalDevice;
typedef struct VkDevice_T*         VkDevice;
typedef struct VkQueue_T*          VkQueue;

#define VKAPI_CALL __stdcall
#define VKAPI_PTR  __stdcall

#define VK_SUCCESS 0

#define VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO                         14u
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO                      5u
#define VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO            1000127001u
#define VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2                 1000059003u
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2       1000059004u
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO 1000071000u
#define VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES          1000071001u
#define VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO          1000072001u
#define VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO                1000072002u
#define VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR         1000073002u
#define VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR           1000073003u

#define VK_IMAGE_TYPE_2D                       1u
#define VK_IMAGE_TILING_OPTIMAL                0u
#define VK_SHARING_MODE_EXCLUSIVE              0u
#define VK_IMAGE_LAYOUT_UNDEFINED              0u
#define VK_SAMPLE_COUNT_1_BIT                  1u
#define VK_IMAGE_CREATE_ALIAS_BIT              0x00000400u
#define VK_IMAGE_USAGE_TRANSFER_SRC_BIT        0x00000001u
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT        0x00000002u
#define VK_IMAGE_USAGE_SAMPLED_BIT             0x00000004u
#define VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT    0x00000010u
#define VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT 0x00000020u
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT    0x00000001u
#define VK_MEMORY_HEAP_DEVICE_LOCAL_BIT        0x00000001u
#define VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT 0x00000002u
#define VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT    0x00000020u
#define VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT 0x00000040u
#define VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT   0x00000001u
#define VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT       0x00000002u
#define VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT       0x00000004u
#define VK_EXTERNAL_MEMORY_FEATURE_PROTECTED_BIT        0x00000008u

#define VK_FORMAT_R8G8B8A8_UNORM      37u
#define VK_FORMAT_R16G16_SFLOAT       83u
#define VK_FORMAT_R16G16B16A16_SFLOAT 97u
#define VK_FORMAT_D32_SFLOAT          126u
#define VK_FORMAT_D24_UNORM_S8_UINT   129u

#define VK_MAX_MEMORY_TYPES 32u
#define VK_MAX_MEMORY_HEAPS 16u

typedef struct VkExtent3D {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} VkExtent3D;

typedef struct VkImageFormatProperties {
    VkExtent3D          maxExtent;
    uint32_t            maxMipLevels;
    uint32_t            maxArrayLayers;
    VkSampleCountFlagBits sampleCounts;
    VkDeviceSize        maxResourceSize;
} VkImageFormatProperties;

typedef struct VkMemoryType {
    VkMemoryPropertyFlags propertyFlags;
    uint32_t              heapIndex;
} VkMemoryType;

typedef struct VkMemoryHeap {
    VkDeviceSize     size;
    VkMemoryHeapFlags flags;
} VkMemoryHeap;

typedef struct VkPhysicalDeviceMemoryProperties {
    uint32_t      memoryTypeCount;
    VkMemoryType  memoryTypes[VK_MAX_MEMORY_TYPES];
    uint32_t      memoryHeapCount;
    VkMemoryHeap  memoryHeaps[VK_MAX_MEMORY_HEAPS];
} VkPhysicalDeviceMemoryProperties;

typedef struct VkExternalMemoryProperties {
    VkExternalMemoryFeatureFlags    externalMemoryFeatures;
    VkExternalMemoryHandleTypeFlags exportFromImportedHandleTypes;
    VkExternalMemoryHandleTypeFlags compatibleHandleTypes;
} VkExternalMemoryProperties;

typedef struct VkPhysicalDeviceExternalImageFormatInfo {
    VkStructureType                       sType;
    const void*                           pNext;
    VkExternalMemoryHandleTypeFlagBits    handleType;
} VkPhysicalDeviceExternalImageFormatInfo;

typedef struct VkExternalImageFormatProperties {
    VkStructureType           sType;
    void*                     pNext;
    VkExternalMemoryProperties externalMemoryProperties;
} VkExternalImageFormatProperties;

typedef struct VkPhysicalDeviceImageFormatInfo2 {
    VkStructureType    sType;
    const void*        pNext;
    VkFormat           format;
    VkImageType        type;
    VkImageTiling      tiling;
    VkImageUsageFlags  usage;
    VkImageCreateFlags flags;
} VkPhysicalDeviceImageFormatInfo2;

typedef struct VkImageFormatProperties2 {
    VkStructureType          sType;
    void*                    pNext;
    VkImageFormatProperties  imageFormatProperties;
} VkImageFormatProperties2;

typedef struct VkExternalMemoryImageCreateInfo {
    VkStructureType                  sType;
    const void*                      pNext;
    VkExternalMemoryHandleTypeFlags  handleTypes;
} VkExternalMemoryImageCreateInfo;

typedef struct VkImageCreateInfo {
    VkStructureType       sType;
    const void*           pNext;
    VkImageCreateFlags    flags;
    VkImageType           imageType;
    VkFormat              format;
    VkExtent3D            extent;
    uint32_t              mipLevels;
    uint32_t              arrayLayers;
    VkSampleCountFlagBits samples;
    VkImageTiling         tiling;
    VkImageUsageFlags     usage;
    VkSharingMode         sharingMode;
    uint32_t              queueFamilyIndexCount;
    const uint32_t*       pQueueFamilyIndices;
    VkImageLayout         initialLayout;
} VkImageCreateInfo;

typedef struct VkMemoryRequirements {
    VkDeviceSize size;
    VkDeviceSize alignment;
    uint32_t     memoryTypeBits;
} VkMemoryRequirements;

typedef struct VkMemoryDedicatedAllocateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkImage         image;
    VkDeviceMemory  buffer;   /* VkBuffer, same 64-bit handle size */
} VkMemoryDedicatedAllocateInfo;

typedef struct VkExportMemoryAllocateInfo {
    VkStructureType                  sType;
    const void*                      pNext;
    VkExternalMemoryHandleTypeFlags  handleTypes;
} VkExportMemoryAllocateInfo;

typedef struct VkMemoryAllocateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkDeviceSize    allocationSize;
    uint32_t        memoryTypeIndex;
} VkMemoryAllocateInfo;

typedef struct VkMemoryGetWin32HandleInfoKHR {
    VkStructureType                       sType;
    const void*                           pNext;
    VkDeviceMemory                        memory;
    VkExternalMemoryHandleTypeFlagBits    handleType;
} VkMemoryGetWin32HandleInfoKHR;

typedef struct VkExtensionProperties {
    char     extensionName[256];
    uint32_t specVersion;
} VkExtensionProperties;

typedef void* (VKAPI_PTR *PFN_vkGetInstanceProcAddr)(VkInstance, const char*);
typedef void* (VKAPI_PTR *PFN_vkGetDeviceProcAddr)(VkDevice, const char*);
typedef VkResult (VKAPI_PTR *PFN_vkEnumerateDeviceExtensionProperties)(
    VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*);
typedef VkResult (VKAPI_PTR *PFN_vkEnumerateInstanceExtensionProperties)(
    const char*, uint32_t*, VkExtensionProperties*);
typedef void (VKAPI_PTR *PFN_vkGetPhysicalDeviceMemoryProperties)(
    VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
typedef VkResult (VKAPI_PTR *PFN_vkGetPhysicalDeviceImageFormatProperties2)(
    VkPhysicalDevice, const VkPhysicalDeviceImageFormatInfo2*,
    VkImageFormatProperties2*);
typedef VkResult (VKAPI_PTR *PFN_vkCreateImage)(
    VkDevice, const VkImageCreateInfo*, const void*, VkImage*);
typedef void (VKAPI_PTR *PFN_vkDestroyImage)(VkDevice, VkImage, const void*);
typedef void (VKAPI_PTR *PFN_vkGetImageMemoryRequirements)(
    VkDevice, VkImage, VkMemoryRequirements*);
typedef VkResult (VKAPI_PTR *PFN_vkAllocateMemory)(
    VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*);
typedef void (VKAPI_PTR *PFN_vkFreeMemory)(VkDevice, VkDeviceMemory, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkBindImageMemory)(
    VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);
typedef VkResult (VKAPI_PTR *PFN_vkGetMemoryWin32HandleKHR)(
    VkDevice, const VkMemoryGetWin32HandleInfoKHR*, HANDLE*);
typedef VkResult (VKAPI_PTR *PFN_vkGetMemoryWin32HandlePropertiesKHR)(
    VkDevice, VkExternalMemoryHandleTypeFlagBits, HANDLE,
    void*);

/* A prefix of VkPhysicalDeviceProperties, long enough for the fields this
   probe reads. The trailing bytes absorb the limits/sparse structures so the
   driver's write never runs past the object. */
typedef struct VkPhysicalDevicePropertiesPrefix {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char     deviceName[256];
    uint8_t  rest[1024];
} VkPhysicalDevicePropertiesPrefix;

typedef void (VKAPI_PTR *PFN_vkGetPhysicalDeviceProperties)(
    VkPhysicalDevice, void*);

/* ---- the DXVK interop interfaces -----------------------------------------
   These are transcribed from DXVK 3.2 src/d3d9/d3d9_interfaces.h. The method
   order is the vtable layout and must never be reordered. The probe only uses
   the first two methods of ID3D9VkInteropDevice; the rest are declared so the
   slots after them stay correct for later work.                              */
static const GUID kIID_ID3D9VkInteropInterface = {
    0x3461a81b, 0xce41, 0x485b, { 0xb6, 0xb5, 0xfc, 0xf0, 0x8b, 0xa6, 0xa6, 0xbd }
};
static const GUID kIID_ID3D9VkInteropInterface1 = {
    0xd6589ed4, 0x7a37, 0x4096, { 0xba, 0xc2, 0x22, 0x3b, 0x25, 0xae, 0x31, 0xd2 }
};
static const GUID kIID_ID3D9VkInteropDevice = {
    0x2eaa4b89, 0x0107, 0x4bdb, { 0x87, 0xf7, 0x0f, 0x54, 0x1c, 0x49, 0x3c, 0xe0 }
};

struct ID3D9VkInteropInterface : public IUnknown {
    virtual void STDMETHODCALLTYPE GetInstanceHandle(VkInstance* instance) = 0;
    virtual void STDMETHODCALLTYPE GetPhysicalDeviceHandle(
        UINT adapter, VkPhysicalDevice* physicalDevice) = 0;
};

struct ID3D9VkInteropInterface1 : public ID3D9VkInteropInterface {
    virtual HRESULT STDMETHODCALLTYPE GetInstanceExtensions(
        UINT* count, const char** names) = 0;
};

struct ID3D9VkInteropDevice : public IUnknown {
    virtual void STDMETHODCALLTYPE GetVulkanHandles(
        VkInstance* instance, VkPhysicalDevice* physicalDevice,
        VkDevice* device) = 0;
    virtual void STDMETHODCALLTYPE GetSubmissionQueue(
        VkQueue* queue, uint32_t* queueIndex, uint32_t* queueFamilyIndex) = 0;
    virtual void STDMETHODCALLTYPE TransitionTextureLayout(
        IUnknown* texture, const void* subresources,
        VkImageLayout oldLayout, VkImageLayout newLayout) = 0;
    virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
    virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
    virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
    virtual void STDMETHODCALLTYPE LockDevice() = 0;
    virtual void STDMETHODCALLTYPE UnlockDevice() = 0;
    virtual bool STDMETHODCALLTYPE WaitForResource(
        IDirect3DResource9* resource, DWORD mapFlags) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateImage(
        const void* description, IDirect3DResource9** result) = 0;
};

/* ---- D3D9 hook state ------------------------------------------------------ */
const int kVtableCreateDevice = 16;
const int kVtablePresent      = 17;

typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT sdkVersion);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(
    IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD,
    D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(
    IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
PresentFn         g_realPresent = NULL;

bool g_deviceProbed = false;
bool g_firstPresentReported = false;
LARGE_INTEGER g_firstPresent = {};

/* ---- logging -------------------------------------------------------------- */
void Log(int level, const char* format, ...) {
    if (!g_api || !g_api->Log) {
        return;
    }
    char buffer[1200];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
    va_end(args);
    g_api->Log(level, buffer);
}

const char* ResultName(VkResult result) {
    switch (result) {
        case 0:      return "VK_SUCCESS";
        case 1:      return "VK_NOT_READY";
        case 2:      return "VK_TIMEOUT";
        case 3:      return "VK_EVENT_SET";
        case 4:      return "VK_EVENT_RESET";
        case 5:      return "VK_INCOMPLETE";
        case -1:     return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case -2:     return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case -3:     return "VK_ERROR_INITIALIZATION_FAILED";
        case -4:     return "VK_ERROR_DEVICE_LOST";
        case -5:     return "VK_ERROR_MEMORY_MAP_FAILED";
        case -6:     return "VK_ERROR_LAYER_NOT_PRESENT";
        case -7:     return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case -8:     return "VK_ERROR_FEATURE_NOT_PRESENT";
        case -9:     return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case -10:    return "VK_ERROR_TOO_MANY_OBJECTS";
        case -11:    return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        default:     return "VK_ERROR_OTHER";
    }
}

const char* FormatName(VkFormat format) {
    switch (format) {
        case VK_FORMAT_R8G8B8A8_UNORM:      return "R8G8B8A8_UNORM";
        case VK_FORMAT_R16G16_SFLOAT:       return "R16G16_SFLOAT";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16_SFLOAT";
        case VK_FORMAT_D32_SFLOAT:          return "D32_SFLOAT";
        case VK_FORMAT_D24_UNORM_S8_UINT:   return "D24_UNORM_S8_UINT";
        default:                            return "other";
    }
}

bool HasExtension(const std::vector<VkExtensionProperties>& list,
                  const char* name) {
    for (size_t i = 0; i < list.size(); ++i) {
        if (_stricmp(list[i].extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

void LogExtensionList(const char* label,
                      const std::vector<VkExtensionProperties>& list,
                      const char* requiredA, const char* requiredB) {
    const bool hasA = HasExtension(list, requiredA);
    const bool hasB = requiredB ? HasExtension(list, requiredB) : true;
    Log(EE_LEVEL_INFO, "dxvkprobe: %s: %u extension(s); %s=%s%s%s%s",
        label, (unsigned)list.size(), requiredA, hasA ? "yes" : "NO",
        requiredB ? ", " : "", requiredB ? requiredB : "",
        requiredB ? (hasB ? "=yes" : "=NO") : "");
}

/* ---- address-space report -------------------------------------------------- */
void ReportAddressSpace() {
    MEMORYSTATUSEX memory;
    ZeroMemory(&memory, sizeof(memory));
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatusEx(&memory);

    PROCESS_MEMORY_COUNTERS_EX counters;
    ZeroMemory(&counters, sizeof(counters));
    counters.cb = sizeof(counters);
    GetProcessMemoryInfo(GetCurrentProcess(),
                         (PROCESS_MEMORY_COUNTERS*)&counters,
                         sizeof(counters));

    /* The largest single free region is what a shared 4K texture has to fit
       into. The walk is bounded by the 32-bit address space and only reads
       page-table metadata. */
    uintptr_t cursor = 0x00010000u;
    const uintptr_t limit = 0xFFFE0000u;
    size_t largestFree = 0;
    while (cursor < limit) {
        MEMORY_BASIC_INFORMATION information;
        if (VirtualQuery((LPCVOID)cursor, &information, sizeof(information)) == 0) {
            break;
        }
        if (information.State == MEM_FREE && information.RegionSize > largestFree) {
            largestFree = information.RegionSize;
        }
        const uintptr_t next =
            (uintptr_t)information.BaseAddress + information.RegionSize;
        if (next <= cursor) {
            break;
        }
        cursor = next;
    }

    Log(EE_LEVEL_INFO,
        "dxvkprobe: process: working set %.1f MiB, commit %.1f MiB, "
        "virtual free %.1f MiB, largest free block %.1f MiB",
        (double)counters.WorkingSetSize / (1024.0 * 1024.0),
        (double)counters.PagefileUsage / (1024.0 * 1024.0),
        (double)memory.ullAvailVirtual / (1024.0 * 1024.0),
        (double)largestFree / (1024.0 * 1024.0));
}

void ReportTextureBudget() {
    /* Four slots in the plan: scene colour, output, depth and motion vectors.
       The scenes are 8 bytes per pixel at RGBA16F/D32; MVs are 4 bytes. */
    const double fourK = 3840.0 * 2160.0;
    const double twoK  = 2560.0 * 1440.0;
    Log(EE_LEVEL_INFO,
        "dxvkprobe: 4K RGBA16F/D32 one texture = %.1f MiB; "
        "four 4K textures = %.1f MiB",
        fourK * 8.0 / (1024.0 * 1024.0),
        fourK * 8.0 * 4.0 / (1024.0 * 1024.0));
    Log(EE_LEVEL_INFO,
        "dxvkprobe: 1440p RGBA16F/D32 one texture = %.1f MiB; "
        "four 1440p textures = %.1f MiB",
        twoK * 8.0 / (1024.0 * 1024.0),
        twoK * 8.0 * 4.0 / (1024.0 * 1024.0));
}

/* ---- extension and format probe ------------------------------------------- */
std::vector<VkExtensionProperties> EnumerateDeviceExtensions(
    PFN_vkEnumerateDeviceExtensionProperties enumerate, VkPhysicalDevice physical) {
    std::vector<VkExtensionProperties> list;
    uint32_t count = 0;
    if (!enumerate || enumerate(physical, NULL, &count, NULL) != VK_SUCCESS ||
        count == 0) {
        return list;
    }
    list.resize(count);
    if (enumerate(physical, NULL, &count, list.data()) != VK_SUCCESS) {
        list.clear();
        return list;
    }
    list.resize(count);
    return list;
}

std::vector<VkExtensionProperties> EnumerateInstanceExtensions(
    PFN_vkEnumerateInstanceExtensionProperties enumerate) {
    std::vector<VkExtensionProperties> list;
    uint32_t count = 0;
    if (!enumerate || enumerate(NULL, &count, NULL) != VK_SUCCESS || count == 0) {
        return list;
    }
    list.resize(count);
    if (enumerate(NULL, &count, list.data()) != VK_SUCCESS) {
        list.clear();
        return list;
    }
    list.resize(count);
    return list;
}

/* Returns true when the format can be imported by the given Win32
   external-memory handle type at the given size, and logs what the driver
   actually reports. */
bool ProbeExternalFormat(PFN_vkGetPhysicalDeviceImageFormatProperties2 query,
                         VkPhysicalDevice physical, VkFormat format,
                         VkExternalMemoryHandleTypeFlagBits handleType,
                         const char* handleLabel,
                         uint32_t width, uint32_t height,
                         VkImageUsageFlags usage) {
    VkPhysicalDeviceExternalImageFormatInfo external;
    ZeroMemory(&external, sizeof(external));
    external.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
    external.handleType = handleType;

    VkExternalImageFormatProperties externalProperties;
    ZeroMemory(&externalProperties, sizeof(externalProperties));
    externalProperties.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;

    VkImageFormatProperties2 properties;
    ZeroMemory(&properties, sizeof(properties));
    properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    properties.pNext = &externalProperties;

    VkPhysicalDeviceImageFormatInfo2 info;
    ZeroMemory(&info, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    info.pNext = &external;
    info.format = format;
    info.type = VK_IMAGE_TYPE_2D;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.flags = 0;

    const VkResult result = query(physical, &info, &properties);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_WARN,
            "dxvkprobe: external %s %s %ux%u -> %s (%d)",
            handleLabel, FormatName(format), width, height,
            ResultName(result), (int)result);
        return false;
    }

    const VkExternalMemoryFeatureFlags features =
        externalProperties.externalMemoryProperties.externalMemoryFeatures;
    const bool importable =
        (features & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0;
    const bool exportable =
        (features & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) != 0;
    const bool dedicatedOnly =
        (features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) != 0;

    Log(EE_LEVEL_INFO,
        "dxvkprobe: external %s %s %ux%u -> features=0x%X "
        "(importable=%u exportable=%u dedicatedOnly=%u), "
        "max %ux%u, maxResource %.1f MiB",
        handleLabel, FormatName(format), width, height, (unsigned)features,
        importable ? 1u : 0u, exportable ? 1u : 0u, dedicatedOnly ? 1u : 0u,
        properties.imageFormatProperties.maxExtent.width,
        properties.imageFormatProperties.maxExtent.height,
        (double)properties.imageFormatProperties.maxResourceSize /
            (1024.0 * 1024.0));

    const bool bigEnough =
        properties.imageFormatProperties.maxExtent.width >= width &&
        properties.imageFormatProperties.maxExtent.height >= height;
    if (!bigEnough) {
        Log(EE_LEVEL_WARN,
            "dxvkprobe:   %s cannot reach %ux%u as an external image",
            FormatName(format), width, height);
    }
    return importable && bigEnough;
}

/* The same query without an external handle: a baseline that proves the
   structure layout is right before the external result is trusted. */
bool ProbePlainFormat(PFN_vkGetPhysicalDeviceImageFormatProperties2 query,
                      VkPhysicalDevice physical, VkFormat format,
                      uint32_t width, uint32_t height,
                      VkImageUsageFlags usage) {
    VkImageFormatProperties2 properties;
    ZeroMemory(&properties, sizeof(properties));
    properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;

    VkPhysicalDeviceImageFormatInfo2 info;
    ZeroMemory(&info, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    info.format = format;
    info.type = VK_IMAGE_TYPE_2D;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;

    const VkResult result = query(physical, &info, &properties);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_WARN, "dxvkprobe: plain %s %ux%u -> %s (%d)",
            FormatName(format), width, height, ResultName(result), (int)result);
        return false;
    }
    Log(EE_LEVEL_INFO, "dxvkprobe: plain %s %ux%u -> max %ux%u, maxResource %.1f MiB",
        FormatName(format), width, height,
        properties.imageFormatProperties.maxExtent.width,
        properties.imageFormatProperties.maxExtent.height,
        (double)properties.imageFormatProperties.maxResourceSize /
            (1024.0 * 1024.0));
    return true;
}

uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                        uint32_t allowed, VkMemoryPropertyFlags wanted) {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((allowed & (1u << i)) == 0) {
            continue;
        }
        if ((memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
            return i;
        }
    }
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((allowed & (1u << i)) != 0) {
            return i;
        }
    }
    return UINT32_MAX;
}

/* The definitive test: create a small external image, allocate dedicated
   exportable memory, ask for the NT handle, then tear it all down. A function
   pointer alone can be non-null while the allocation still fails. */
bool ExportRoundTrip(VkInstance instance, VkDevice device,
                     VkPhysicalDevice physical,
                     PFN_vkGetDeviceProcAddr getDeviceProc,
                     PFN_vkGetInstanceProcAddr getInstanceProc) {
    PFN_vkGetPhysicalDeviceMemoryProperties getMemoryProperties =
        (PFN_vkGetPhysicalDeviceMemoryProperties)
            getInstanceProc(instance, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkCreateImage createImage =
        (PFN_vkCreateImage)getDeviceProc(device, "vkCreateImage");
    PFN_vkDestroyImage destroyImage =
        (PFN_vkDestroyImage)getDeviceProc(device, "vkDestroyImage");
    PFN_vkGetImageMemoryRequirements getRequirements =
        (PFN_vkGetImageMemoryRequirements)
            getDeviceProc(device, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory allocateMemory =
        (PFN_vkAllocateMemory)getDeviceProc(device, "vkAllocateMemory");
    PFN_vkFreeMemory freeMemory =
        (PFN_vkFreeMemory)getDeviceProc(device, "vkFreeMemory");
    PFN_vkBindImageMemory bindImageMemory =
        (PFN_vkBindImageMemory)getDeviceProc(device, "vkBindImageMemory");
    PFN_vkGetMemoryWin32HandleKHR getHandle =
        (PFN_vkGetMemoryWin32HandleKHR)
            getDeviceProc(device, "vkGetMemoryWin32HandleKHR");

    if (!getMemoryProperties || !createImage || !destroyImage ||
        !getRequirements || !allocateMemory || !freeMemory ||
        !bindImageMemory || !getHandle) {
        Log(EE_LEVEL_WARN, "dxvkprobe: export round trip: entry points missing");
        return false;
    }

    VkPhysicalDeviceMemoryProperties memory;
    ZeroMemory(&memory, sizeof(memory));
    getMemoryProperties(physical, &memory);

    VkExternalMemoryImageCreateInfo external;
    ZeroMemory(&external, sizeof(external));
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    VkImageCreateInfo imageInfo;
    ZeroMemory(&imageInfo, sizeof(imageInfo));
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.pNext = &external;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    imageInfo.extent.width = 64;
    imageInfo.extent.height = 64;
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                      VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage image = 0;
    VkResult result = createImage(device, &imageInfo, NULL, &image);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_WARN, "dxvkprobe: export round trip: create image -> %s",
            ResultName(result));
        return false;
    }

    VkMemoryRequirements requirements;
    ZeroMemory(&requirements, sizeof(requirements));
    getRequirements(device, image, &requirements);

    const uint32_t memoryType = FindMemoryType(
        memory, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memoryType == UINT32_MAX) {
        Log(EE_LEVEL_WARN, "dxvkprobe: export round trip: no memory type");
        destroyImage(device, image, NULL);
        return false;
    }

    VkMemoryDedicatedAllocateInfo dedicated;
    ZeroMemory(&dedicated, sizeof(dedicated));
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.image = image;

    VkExportMemoryAllocateInfo exportInfo;
    ZeroMemory(&exportInfo, sizeof(exportInfo));
    exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    exportInfo.pNext = &dedicated;
    exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    VkMemoryAllocateInfo allocation;
    ZeroMemory(&allocation, sizeof(allocation));
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.pNext = &exportInfo;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType;

    VkDeviceMemory deviceMemory = 0;
    result = allocateMemory(device, &allocation, NULL, &deviceMemory);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_WARN, "dxvkprobe: export round trip: allocate %u bytes -> %s",
            (unsigned)requirements.size, ResultName(result));
        destroyImage(device, image, NULL);
        return false;
    }

    result = bindImageMemory(device, image, deviceMemory, 0);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_WARN, "dxvkprobe: export round trip: bind -> %s",
            ResultName(result));
        freeMemory(device, deviceMemory, NULL);
        destroyImage(device, image, NULL);
        return false;
    }

    VkMemoryGetWin32HandleInfoKHR handleInfo;
    ZeroMemory(&handleInfo, sizeof(handleInfo));
    handleInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    handleInfo.memory = deviceMemory;
    handleInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    HANDLE handle = NULL;
    result = getHandle(device, &handleInfo, &handle);
    if (result == VK_SUCCESS && handle != NULL) {
        Log(EE_LEVEL_INFO,
            "dxvkprobe: export round trip OK: %u-byte image, type %u, "
            "handle %p", (unsigned)requirements.size, memoryType, handle);
        CloseHandle(handle);
    } else {
        Log(EE_LEVEL_WARN,
            "dxvkprobe: export round trip: get handle -> %s, handle %p",
            ResultName(result), handle);
    }

    freeMemory(device, deviceMemory, NULL);
    destroyImage(device, image, NULL);
    return result == VK_SUCCESS && handle != NULL;
}

void ProbeInterop(IDirect3DDevice9* device) {
    if (g_deviceProbed || !device) {
        return;
    }
    g_deviceProbed = true;

    ID3D9VkInteropDevice* interop = NULL;
    const HRESULT queryResult = device->QueryInterface(
        kIID_ID3D9VkInteropDevice, reinterpret_cast<void**>(&interop));
    Log(EE_LEVEL_INFO, "dxvkprobe: ID3D9VkInteropDevice QueryInterface -> 0x%08X, %p",
        (unsigned)queryResult, (void*)interop);
    if (FAILED(queryResult) || !interop) {
        Log(EE_LEVEL_ERROR,
            "dxvkprobe: STOP - DXVK interop device is not exposed by this d3d9.dll");
        return;
    }

    VkInstance instance = NULL;
    VkPhysicalDevice physical = NULL;
    VkDevice vulkanDevice = NULL;
    interop->GetVulkanHandles(&instance, &physical, &vulkanDevice);

    VkQueue queue = NULL;
    uint32_t queueIndex = 0;
    uint32_t queueFamily = 0;
    interop->GetSubmissionQueue(&queue, &queueIndex, &queueFamily);

    Log(EE_LEVEL_INFO,
        "dxvkprobe: Vulkan handles: instance %p, physical %p, device %p, "
        "queue %p (index %u, family %u)",
        (void*)instance, (void*)physical, (void*)vulkanDevice, (void*)queue,
        queueIndex, queueFamily);

    if (!instance || !physical || !vulkanDevice) {
        Log(EE_LEVEL_ERROR, "dxvkprobe: STOP - DXVK returned null Vulkan handles");
        interop->Release();
        return;
    }

    HMODULE vulkanModule = LoadLibraryA("vulkan-1.dll");
    if (!vulkanModule) {
        Log(EE_LEVEL_ERROR, "dxvkprobe: STOP - vulkan-1.dll did not load (%lu)",
            (unsigned long)GetLastError());
        interop->Release();
        return;
    }

    PFN_vkGetInstanceProcAddr getInstanceProc =
        (PFN_vkGetInstanceProcAddr)GetProcAddress(vulkanModule, "vkGetInstanceProcAddr");
    if (!getInstanceProc) {
        Log(EE_LEVEL_ERROR, "dxvkprobe: STOP - vkGetInstanceProcAddr is missing");
        interop->Release();
        return;
    }

    PFN_vkGetDeviceProcAddr getDeviceProc =
        (PFN_vkGetDeviceProcAddr)getInstanceProc(instance, "vkGetDeviceProcAddr");
    if (!getDeviceProc) {
        Log(EE_LEVEL_ERROR, "dxvkprobe: STOP - vkGetDeviceProcAddr is missing");
        interop->Release();
        return;
    }

    PFN_vkEnumerateDeviceExtensionProperties enumerateDevice =
        (PFN_vkEnumerateDeviceExtensionProperties)
            getInstanceProc(instance, "vkEnumerateDeviceExtensionProperties");
    PFN_vkEnumerateInstanceExtensionProperties enumerateInstance =
        (PFN_vkEnumerateInstanceExtensionProperties)
            getInstanceProc(NULL, "vkEnumerateInstanceExtensionProperties");

    const std::vector<VkExtensionProperties> instanceExtensions =
        EnumerateInstanceExtensions(enumerateInstance);
    LogExtensionList("instance extensions", instanceExtensions,
                     "VK_KHR_external_memory_capabilities",
                     "VK_KHR_external_semaphore_capabilities");

    const std::vector<VkExtensionProperties> deviceExtensions =
        EnumerateDeviceExtensions(enumerateDevice, physical);
    LogExtensionList("device extensions", deviceExtensions,
                     "VK_KHR_external_memory_win32",
                     "VK_KHR_external_semaphore_win32");

    /* Import is done by vkAllocateMemory with VkImportMemoryWin32HandleInfoKHR;
       there is no vkImportMemoryWin32HandleKHR entry point. The functions that
       must exist are the handle-getters and the semaphore import. */
    const char* deviceEntryPoints[] = {
        "vkGetMemoryWin32HandleKHR",
        "vkGetMemoryWin32HandlePropertiesKHR",
        "vkCreateSemaphore",
        "vkGetSemaphoreWin32HandleKHR",
        "vkImportSemaphoreWin32HandleKHR",
        "vkWaitSemaphores",
        "vkGetSemaphoreCounterValue",
        "vkSignalSemaphore"
    };
    int present = 0;
    Log(EE_LEVEL_INFO, "dxvkprobe: device entry points resolved on DXVK's VkDevice:");
    for (size_t i = 0; i < sizeof(deviceEntryPoints) / sizeof(deviceEntryPoints[0]); ++i) {
        void* address = getDeviceProc(vulkanDevice, deviceEntryPoints[i]);
        if (address) {
            ++present;
        }
        Log(EE_LEVEL_INFO, "dxvkprobe:   %-40s %p", deviceEntryPoints[i], address);
    }
    Log(EE_LEVEL_INFO, "dxvkprobe: %d/%u entry points resolved", present,
        (unsigned)(sizeof(deviceEntryPoints) / sizeof(deviceEntryPoints[0])));

    PFN_vkGetPhysicalDeviceProperties getProperties =
        (PFN_vkGetPhysicalDeviceProperties)
            getInstanceProc(instance, "vkGetPhysicalDeviceProperties");
    if (getProperties) {
        VkPhysicalDevicePropertiesPrefix properties;
        ZeroMemory(&properties, sizeof(properties));
        getProperties(physical, &properties);
        Log(EE_LEVEL_INFO,
            "dxvkprobe: Vulkan device: %s, vendor 0x%04X, device 0x%04X, "
            "type %u, api %u.%u.%u, driver %u",
            properties.deviceName, properties.vendorID, properties.deviceID,
            properties.deviceType,
            (properties.apiVersion >> 22) & 0x7Fu,
            (properties.apiVersion >> 12) & 0x3FFu,
            properties.apiVersion & 0xFFFu,
            properties.driverVersion);
    }

    PFN_vkGetPhysicalDeviceImageFormatProperties2 queryFormat =
        (PFN_vkGetPhysicalDeviceImageFormatProperties2)
            getInstanceProc(instance, "vkGetPhysicalDeviceImageFormatProperties2");
    if (queryFormat) {
        const VkImageUsageFlags colourUsage =
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageUsageFlags colourWriteUsage =
            colourUsage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        const VkImageUsageFlags depthUsage =
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        ProbePlainFormat(queryFormat, physical,
                         VK_FORMAT_R16G16B16A16_SFLOAT, 3840, 2160, colourUsage);

        /* The helper owns D3D12 textures, so D3D12_RESOURCE (and D3D12_HEAP)
           are the handle types that matter. OPAQUE_WIN32 is the export path
           used by the CPU bridge. */
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_R16G16B16A16_SFLOAT,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
                            "D3D12_RESOURCE", 3840, 2160, colourUsage);
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_R16G16B16A16_SFLOAT,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
                            "D3D12_RESOURCE+RT", 3840, 2160, colourWriteUsage);
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_R8G8B8A8_UNORM,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
                            "D3D12_RESOURCE", 3840, 2160, colourUsage);
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_R16G16_SFLOAT,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
                            "D3D12_RESOURCE", 3840, 2160, colourUsage);
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_D32_SFLOAT,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
                            "D3D12_RESOURCE", 3840, 2160, depthUsage);
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_D24_UNORM_S8_UINT,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
                            "D3D12_RESOURCE", 3840, 2160, depthUsage);
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_R16G16B16A16_SFLOAT,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
                            "D3D12_HEAP", 3840, 2160, colourUsage);
        ProbeExternalFormat(queryFormat, physical,
                            VK_FORMAT_R16G16B16A16_SFLOAT,
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
                            "OPAQUE_WIN32", 3840, 2160, colourUsage);
    } else {
        Log(EE_LEVEL_WARN,
            "dxvkprobe: vkGetPhysicalDeviceImageFormatProperties2 is missing");
    }

    ExportRoundTrip(instance, vulkanDevice, physical, getDeviceProc, getInstanceProc);

    ReportAddressSpace();
    ReportTextureBudget();

    interop->Release();
}

/* ---- D3D9 detours --------------------------------------------------------- */
void HookDevicePresent(IDirect3DDevice9* device);

void ReportInteropInterface(IDirect3D9* direct3d) {
    ID3D9VkInteropInterface* interop = NULL;
    const HRESULT result = direct3d->QueryInterface(
        kIID_ID3D9VkInteropInterface, reinterpret_cast<void**>(&interop));
    Log(EE_LEVEL_INFO, "dxvkprobe: ID3D9VkInteropInterface QueryInterface -> 0x%08X, %p",
        (unsigned)result, (void*)interop);
    if (FAILED(result) || !interop) {
        return;
    }

    VkInstance instance = NULL;
    VkPhysicalDevice physical = NULL;
    interop->GetInstanceHandle(&instance);
    interop->GetPhysicalDeviceHandle(0, &physical);
    Log(EE_LEVEL_INFO,
        "dxvkprobe: adapter 0: Vulkan instance %p, physical device %p",
        (void*)instance, (void*)physical);

    ID3D9VkInteropInterface1* extended = NULL;
    if (SUCCEEDED(interop->QueryInterface(
            kIID_ID3D9VkInteropInterface1, reinterpret_cast<void**>(&extended))) &&
        extended) {
        UINT count = 0;
        HRESULT listResult = extended->GetInstanceExtensions(&count, NULL);
        if (listResult == S_OK || listResult == S_FALSE ||
            listResult == HRESULT_FROM_WIN32(ERROR_MORE_DATA) ||
            (listResult != S_OK && count > 0)) {
            if (count > 0 && count <= 64) {
                const char* names[64] = {};
                UINT filled = count;
                listResult = extended->GetInstanceExtensions(&filled, names);
                Log(EE_LEVEL_INFO,
                    "dxvkprobe: enabled instance extensions (%u, result 0x%08X):",
                    (unsigned)filled, (unsigned)listResult);
                for (UINT i = 0; i < filled && i < count; ++i) {
                    Log(EE_LEVEL_INFO, "dxvkprobe:   %s", names[i] ? names[i] : "(null)");
                }
            }
        }
        extended->Release();
    }
    interop->Release();
}

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(
    IDirect3D9* self, UINT adapter, D3DDEVTYPE type, HWND window,
    DWORD behaviour, D3DPRESENT_PARAMETERS* parameters,
    IDirect3DDevice9** device) {
    if (!g_realCreateDevice) {
        Log(EE_LEVEL_ERROR, "dxvkprobe: CreateDevice without a real function");
        return D3DERR_INVALIDCALL;
    }

    const HRESULT result = g_realCreateDevice(self, adapter, type, window,
                                              behaviour, parameters, device);
    Log(EE_LEVEL_INFO,
        "dxvkprobe: CreateDevice(adapter %u, %ux%u, windowed=%u) -> 0x%08X",
        adapter, parameters ? parameters->BackBufferWidth : 0,
        parameters ? parameters->BackBufferHeight : 0,
        parameters ? parameters->Windowed : 0, (unsigned)result);

    if (SUCCEEDED(result) && device && *device) {
        HookDevicePresent(*device);
        ProbeInterop(*device);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* device,
                                        const RECT* source,
                                        const RECT* destination, HWND window,
                                        const RGNDATA* dirty) {
    if (!g_firstPresentReported) {
        if (g_firstPresent.QuadPart == 0) {
            QueryPerformanceCounter(&g_firstPresent);
        } else {
            LARGE_INTEGER frequency;
            LARGE_INTEGER now;
            QueryPerformanceFrequency(&frequency);
            QueryPerformanceCounter(&now);
            const double seconds =
                (double)(now.QuadPart - g_firstPresent.QuadPart) /
                (double)frequency.QuadPart;
            if (seconds >= 10.0) {
                g_firstPresentReported = true;
                Log(EE_LEVEL_INFO,
                    "dxvkprobe: after %.1f s of rendering:", seconds);
                ReportAddressSpace();
                ReportTextureBudget();
            }
        }
    }
    if (!g_realPresent) {
        return D3DERR_INVALIDCALL;
    }
    return g_realPresent(device, source, destination, window, dirty);
}

/* ---- installation --------------------------------------------------------- */
IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    IDirect3D9* direct3d = g_realDirect3DCreate9(sdkVersion);
    if (!direct3d) {
        Log(EE_LEVEL_ERROR, "dxvkprobe: Direct3DCreate9 returned null");
        return NULL;
    }

    ReportInteropInterface(direct3d);

    void** vtable = *(void***)direct3d;
    if (vtable[kVtableCreateDevice] != (void*)&CreateDeviceDetour) {
        g_realCreateDevice = (CreateDeviceFn)hook::PatchVtable(
            vtable, kVtableCreateDevice, (void*)&CreateDeviceDetour);
        Log(EE_LEVEL_INFO, "dxvkprobe: CreateDevice hooked (real %p)",
            (void*)g_realCreateDevice);
    } else if (!g_realCreateDevice) {
        Log(EE_LEVEL_ERROR, "dxvkprobe: CreateDevice already points at us with no original");
    }
    return direct3d;
}

void HookDevicePresent(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }
    void** vtable = *(void***)device;
    if (vtable[kVtablePresent] != (void*)&PresentDetour) {
        g_realPresent = (PresentFn)hook::PatchVtable(
            vtable, kVtablePresent, (void*)&PresentDetour);
    }
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    /* The present hook is installed inside CreateDeviceDetour, after the real
       device exists, so this file only has to publish the early IAT hook. */
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    void* previous = hook::PatchIat(mainModule, "d3d9.dll", "Direct3DCreate9",
                                    (void*)&Direct3DCreate9Detour);
    if (!previous) {
        Log(EE_LEVEL_ERROR,
            "dxvkprobe: Direct3DCreate9 is not in the import table of %08X - nothing hooked",
            (unsigned)mainModule);
        return 0;
    }
    g_realDirect3DCreate9 = (Direct3DCreate9Fn)previous;

    Log(EE_LEVEL_INFO, "dxvkprobe: Direct3DCreate9 hooked (real %p)", previous);

    /* Report the PE LAA flag, because the 4K shared-texture budget depends on
       the 32-bit process actually having the large address space. */
    const IMAGE_NT_HEADERS32* headers = pe::NtHeaders(mainModule);
    if (headers) {
        const bool laa =
            (headers->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
        Log(EE_LEVEL_INFO, "dxvkprobe: main module %08X, large-address-aware=%u",
            (unsigned)mainModule, laa ? 1u : 0u);
    }
    return 1;
}
