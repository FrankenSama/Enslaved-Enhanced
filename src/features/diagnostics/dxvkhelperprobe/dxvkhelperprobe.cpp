/* ---------------------------------------------------------------------------
   Enslaved Enhanced - DXVK helper handoff probe
   ---------------------------------------------------------------------------
   Development probe for the 64-bit upscaler split. It:

     - starts EnslavedEnhanced\upscaler\helper.exe,
     - sends the game PID and desired texture size over the named pipe,
     - receives a duplicated D3D12 texture handle and fence handle,
     - imports them into DXVK's VkDevice as a VkImage and a timeline
       VkSemaphore,
     - logs the result and releases everything.

   It does not touch the frame. This proves the cross-process handoff and the
   DXVK external-memory import path before the copy/fence loop is written.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <d3d9.h>

#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/hook.h"
#include "core/upscaler_protocol.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* ---- minimal Vulkan ABI -------------------------------------------------- */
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
typedef uint32_t VkMemoryPropertyFlags;
typedef uint32_t VkSemaphoreType;
typedef uint32_t VkSemaphoreImportFlags;
typedef uint32_t VkAccessFlags;
typedef uint32_t VkPipelineStageFlags;
typedef uint32_t VkDependencyFlags;
typedef uint32_t VkImageAspectFlags;
typedef uint32_t VkBufferUsageFlags;
typedef uint32_t VkBufferCreateFlags;
typedef uint32_t VkFenceCreateFlags;
typedef uint32_t VkMemoryMapFlags;

typedef uint64_t VkImage;
typedef uint64_t VkDeviceMemory;
typedef uint64_t VkSemaphore;
typedef uint64_t VkBuffer;
typedef struct VkInstance_T*       VkInstance;
typedef struct VkPhysicalDevice_T* VkPhysicalDevice;
typedef struct VkDevice_T*         VkDevice;

#define VKAPI_PTR __stdcall
#define VK_SUCCESS 0

#define VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO                          14u
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO                       5u
#define VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO                      9u
#define VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO                 1000207002u
#define VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO             1000127001u
#define VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO          1000072001u
#define VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR        1000073000u
#define VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR     1000078000u

#define VK_IMAGE_TYPE_2D                       1u
#define VK_IMAGE_TILING_OPTIMAL                0u
#define VK_SHARING_MODE_EXCLUSIVE              0u
#define VK_IMAGE_LAYOUT_UNDEFINED              0u
#define VK_SAMPLE_COUNT_1_BIT                  1u
#define VK_IMAGE_USAGE_TRANSFER_SRC_BIT        0x00000001u
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT        0x00000002u
#define VK_IMAGE_USAGE_SAMPLED_BIT             0x00000004u
#define VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT    0x00000010u
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT    0x00000001u
#define VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT 0x00000040u
#define VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT 0x00000008u
#define VK_SEMAPHORE_TYPE_TIMELINE             1u
#define VK_FORMAT_R16G16B16A16_SFLOAT          97u

#define VK_IMAGE_LAYOUT_GENERAL                1u
#define VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL   6u
#define VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL   7u

#define VK_IMAGE_ASPECT_COLOR_BIT              0x00000001u
#define VK_BUFFER_USAGE_TRANSFER_SRC_BIT       0x00000001u
#define VK_BUFFER_USAGE_TRANSFER_DST_BIT       0x00000002u
#define VK_ACCESS_TRANSFER_READ_BIT            0x00000800u
#define VK_ACCESS_TRANSFER_WRITE_BIT           0x00001000u
#define VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT      0x00000001u
#define VK_PIPELINE_STAGE_TRANSFER_BIT         0x00001000u
#define VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT   0x00002000u
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT    0x00000002u
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT   0x00000004u
#define VK_QUEUE_FAMILY_EXTERNAL               0xFFFFFFFEu
#define VK_QUEUE_FAMILY_IGNORED                0xFFFFFFFFu

#define VK_MAX_MEMORY_TYPES 32u
#define VK_MAX_MEMORY_HEAPS 16u

typedef struct VkExtent3D {
    uint32_t width, height, depth;
} VkExtent3D;

typedef struct VkImageCreateInfo {
    VkStructureType    sType;
    const void*        pNext;
    VkImageCreateFlags flags;
    VkImageType        imageType;
    VkFormat           format;
    VkExtent3D         extent;
    uint32_t           mipLevels;
    uint32_t           arrayLayers;
    VkSampleCountFlagBits samples;
    VkImageTiling      tiling;
    VkImageUsageFlags  usage;
    VkSharingMode      sharingMode;
    uint32_t           queueFamilyIndexCount;
    const uint32_t*    pQueueFamilyIndices;
    VkImageLayout      initialLayout;
} VkImageCreateInfo;

typedef struct VkExternalMemoryImageCreateInfo {
    VkStructureType                  sType;
    const void*                      pNext;
    VkExternalMemoryHandleTypeFlags  handleTypes;
} VkExternalMemoryImageCreateInfo;

typedef struct VkMemoryRequirements {
    VkDeviceSize size;
    VkDeviceSize alignment;
    uint32_t     memoryTypeBits;
} VkMemoryRequirements;

typedef struct VkMemoryDedicatedAllocateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkImage         image;
    uint64_t        buffer;
} VkMemoryDedicatedAllocateInfo;

typedef struct VkImportMemoryWin32HandleInfoKHR {
    VkStructureType                       sType;
    const void*                           pNext;
    VkExternalMemoryHandleTypeFlagBits    handleType;
    HANDLE                                handle;
    const wchar_t*                        name;
} VkImportMemoryWin32HandleInfoKHR;

typedef struct VkMemoryAllocateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkDeviceSize    allocationSize;
    uint32_t        memoryTypeIndex;
} VkMemoryAllocateInfo;

typedef struct VkMemoryType {
    VkMemoryPropertyFlags propertyFlags;
    uint32_t              heapIndex;
} VkMemoryType;

typedef struct VkMemoryHeap {
    VkDeviceSize size;
    uint32_t     flags;
} VkMemoryHeap;

typedef struct VkPhysicalDeviceMemoryProperties {
    uint32_t     memoryTypeCount;
    VkMemoryType memoryTypes[VK_MAX_MEMORY_TYPES];
    uint32_t     memoryHeapCount;
    VkMemoryHeap memoryHeaps[VK_MAX_MEMORY_HEAPS];
} VkPhysicalDeviceMemoryProperties;

typedef struct VkSemaphoreTypeCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkSemaphoreType semaphoreType;
    uint64_t        initialValue;
} VkSemaphoreTypeCreateInfo;

typedef struct VkSemaphoreCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
} VkSemaphoreCreateInfo;

typedef struct VkImportSemaphoreWin32HandleInfoKHR {
    VkStructureType                       sType;
    const void*                           pNext;
    VkSemaphore                           semaphore;
    VkSemaphoreImportFlags                flags;
    uint32_t                              handleType;
    HANDLE                                handle;
    const wchar_t*                        name;
} VkImportSemaphoreWin32HandleInfoKHR;

typedef uint64_t VkCommandPool;
typedef uintptr_t VkCommandBuffer;  /* dispatchable handle: pointer-sized */
typedef uint64_t VkFence;
typedef struct VkQueue_T* VkQueue;

typedef struct VkCommandPoolCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    uint32_t        flags;
    uint32_t        queueFamilyIndex;
} VkCommandPoolCreateInfo;

typedef struct VkCommandBufferAllocateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkCommandPool   commandPool;
    uint32_t        level;
    uint32_t        commandBufferCount;
} VkCommandBufferAllocateInfo;

typedef struct VkCommandBufferBeginInfo {
    VkStructureType sType;
    const void*     pNext;
    uint32_t        flags;
    const void*     pInheritanceInfo;
} VkCommandBufferBeginInfo;

typedef struct VkSubmitInfo {
    VkStructureType          sType;
    const void*              pNext;
    uint32_t                 waitSemaphoreCount;
    const VkSemaphore*       pWaitSemaphores;
    const uint32_t*          pWaitDstStageMask;
    uint32_t                 commandBufferCount;
    const VkCommandBuffer*   pCommandBuffers;
    uint32_t                 signalSemaphoreCount;
    const VkSemaphore*       pSignalSemaphores;
} VkSubmitInfo;

typedef struct VkTimelineSemaphoreSubmitInfo {
    VkStructureType sType;
    const void*     pNext;
    uint32_t        waitSemaphoreValueCount;
    const uint64_t* pWaitSemaphoreValues;
    uint32_t        signalSemaphoreValueCount;
    const uint64_t* pSignalSemaphoreValues;
} VkTimelineSemaphoreSubmitInfo;

typedef struct VkSemaphoreWaitInfo {
    VkStructureType       sType;
    const void*           pNext;
    uint32_t              flags;
    uint32_t              semaphoreCount;
    const VkSemaphore*    pSemaphores;
    const uint64_t*       pValues;
} VkSemaphoreWaitInfo;

typedef struct VkSemaphoreSignalInfo {
    VkStructureType sType;
    const void*     pNext;
    VkSemaphore     semaphore;
    uint64_t        value;
} VkSemaphoreSignalInfo;

typedef struct VkOffset3D {
    int32_t x, y, z;
} VkOffset3D;

typedef struct VkBufferCreateInfo {
    VkStructureType      sType;
    const void*          pNext;
    VkBufferCreateFlags  flags;
    VkDeviceSize         size;
    VkBufferUsageFlags   usage;
    VkSharingMode        sharingMode;
    uint32_t             queueFamilyIndexCount;
    const uint32_t*      pQueueFamilyIndices;
} VkBufferCreateInfo;

typedef struct VkImageSubresourceRange {
    VkImageAspectFlags aspectMask;
    uint32_t           baseMipLevel;
    uint32_t           levelCount;
    uint32_t           baseArrayLayer;
    uint32_t           layerCount;
} VkImageSubresourceRange;

typedef struct VkImageSubresourceLayers {
    VkImageAspectFlags aspectMask;
    uint32_t           mipLevel;
    uint32_t           baseArrayLayer;
    uint32_t           layerCount;
} VkImageSubresourceLayers;

typedef struct VkImageMemoryBarrier {
    VkStructureType          sType;
    const void*              pNext;
    VkAccessFlags            srcAccessMask;
    VkAccessFlags            dstAccessMask;
    VkImageLayout            oldLayout;
    VkImageLayout            newLayout;
    uint32_t                 srcQueueFamilyIndex;
    uint32_t                 dstQueueFamilyIndex;
    VkImage                  image;
    VkImageSubresourceRange  subresourceRange;
} VkImageMemoryBarrier;

typedef struct VkBufferImageCopy {
    VkDeviceSize             bufferOffset;
    uint32_t                 bufferRowLength;
    uint32_t                 bufferImageHeight;
    VkImageSubresourceLayers imageSubresource;
    VkOffset3D               imageOffset;
    VkExtent3D               imageExtent;
} VkBufferImageCopy;

typedef struct VkFenceCreateInfo {
    VkStructureType    sType;
    const void*        pNext;
    VkFenceCreateFlags flags;
} VkFenceCreateInfo;

#define VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO               1000207005u

#define VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO            39u
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO        40u
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO           42u
#define VK_STRUCTURE_TYPE_SUBMIT_INFO                         4u
#define VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO      1000207003u
#define VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO                 1000207004u
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO                  12u
#define VK_STRUCTURE_TYPE_FENCE_CREATE_INFO                   8u
#define VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER                45u
#define VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT       0x00000002u
#define VK_COMMAND_BUFFER_LEVEL_PRIMARY                       0u
#define VK_PIPELINE_STAGE_ALL_COMMANDS_BIT                    0x00010000u

typedef void* (VKAPI_PTR *PFN_vkGetInstanceProcAddr)(VkInstance, const char*);
typedef void* (VKAPI_PTR *PFN_vkGetDeviceProcAddr)(VkDevice, const char*);
typedef void (VKAPI_PTR *PFN_vkGetPhysicalDeviceMemoryProperties)(
    VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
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
typedef VkResult (VKAPI_PTR *PFN_vkCreateSemaphore)(
    VkDevice, const VkSemaphoreCreateInfo*, const void*, VkSemaphore*);
typedef void (VKAPI_PTR *PFN_vkDestroySemaphore)(
    VkDevice, VkSemaphore, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkImportSemaphoreWin32HandleKHR)(
    VkDevice, const VkImportSemaphoreWin32HandleInfoKHR*);
typedef VkResult (VKAPI_PTR *PFN_vkCreateCommandPool)(
    VkDevice, const VkCommandPoolCreateInfo*, const void*, VkCommandPool*);
typedef void (VKAPI_PTR *PFN_vkDestroyCommandPool)(
    VkDevice, VkCommandPool, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkAllocateCommandBuffers)(
    VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
typedef VkResult (VKAPI_PTR *PFN_vkBeginCommandBuffer)(
    VkCommandBuffer, const VkCommandBufferBeginInfo*);
typedef VkResult (VKAPI_PTR *PFN_vkEndCommandBuffer)(VkCommandBuffer);
typedef VkResult (VKAPI_PTR *PFN_vkQueueSubmit)(
    VkQueue, uint32_t, const VkSubmitInfo*, VkFence);
typedef VkResult (VKAPI_PTR *PFN_vkWaitSemaphores)(
    VkDevice, const VkSemaphoreWaitInfo*, uint64_t);
typedef VkResult (VKAPI_PTR *PFN_vkSignalSemaphore)(
    VkDevice, const VkSemaphoreSignalInfo*);
typedef VkResult (VKAPI_PTR *PFN_vkCreateBuffer)(
    VkDevice, const VkBufferCreateInfo*, const void*, VkBuffer*);
typedef void (VKAPI_PTR *PFN_vkDestroyBuffer)(VkDevice, VkBuffer, const void*);
typedef void (VKAPI_PTR *PFN_vkGetBufferMemoryRequirements)(
    VkDevice, VkBuffer, VkMemoryRequirements*);
typedef VkResult (VKAPI_PTR *PFN_vkBindBufferMemory)(
    VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
typedef VkResult (VKAPI_PTR *PFN_vkCreateFence)(
    VkDevice, const VkFenceCreateInfo*, const void*, VkFence*);
typedef void (VKAPI_PTR *PFN_vkDestroyFence)(VkDevice, VkFence, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkWaitForFences)(
    VkDevice, uint32_t, const VkFence*, uint32_t, uint64_t);
typedef VkResult (VKAPI_PTR *PFN_vkResetFences)(
    VkDevice, uint32_t, const VkFence*);
typedef VkResult (VKAPI_PTR *PFN_vkResetCommandBuffer)(
    VkCommandBuffer, VkFlags);
typedef void (VKAPI_PTR *PFN_vkCmdPipelineBarrier)(
    VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags,
    VkDependencyFlags, uint32_t, const void*, uint32_t, const void*,
    uint32_t, const VkImageMemoryBarrier*);
typedef void (VKAPI_PTR *PFN_vkCmdCopyBufferToImage)(
    VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, uint32_t,
    const VkBufferImageCopy*);
typedef void (VKAPI_PTR *PFN_vkCmdCopyImageToBuffer)(
    VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, uint32_t,
    const VkBufferImageCopy*);
typedef VkResult (VKAPI_PTR *PFN_vkMapMemory)(
    VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize,
    VkMemoryMapFlags, void**);
typedef void (VKAPI_PTR *PFN_vkUnmapMemory)(VkDevice, VkDeviceMemory);

/* ---- DXVK interop -------------------------------------------------------- */
static const GUID kIID_ID3D9VkInteropDevice = {
    0x2eaa4b89, 0x0107, 0x4bdb, { 0x87, 0xf7, 0x0f, 0x54, 0x1c, 0x49, 0x3c, 0xe0 }
};

struct ID3D9VkInteropDevice : public IUnknown {
    virtual void STDMETHODCALLTYPE GetVulkanHandles(
        VkInstance* instance, VkPhysicalDevice* physicalDevice,
        VkDevice* device) = 0;
    virtual void STDMETHODCALLTYPE GetSubmissionQueue(
        void** queue, uint32_t* queueIndex, uint32_t* queueFamilyIndex) = 0;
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

/* ---- D3D9 hooks ---------------------------------------------------------- */
const int kVtableCreateDevice = 16;

typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT sdkVersion);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(
    IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD,
    D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
bool g_probed = false;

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
        case 0:  return "VK_SUCCESS";
        case -1: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case -2: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case -3: return "VK_ERROR_INITIALIZATION_FAILED";
        case -4: return "VK_ERROR_DEVICE_LOST";
        case -8: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case -11: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        default: return "VK_ERROR_OTHER";
    }
}

bool ReadPipe(HANDLE pipe, void* data, DWORD size) {
    DWORD read = 0;
    return ReadFile(pipe, data, size, &read, NULL) && read == size;
}

bool WritePipe(HANDLE pipe, const void* data, DWORD size) {
    DWORD written = 0;
    return WriteFile(pipe, data, size, &written, NULL) && written == size;
}

uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                        uint32_t allowed) {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((allowed & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags &
             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            return i;
        }
    }
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if (allowed & (1u << i)) {
            return i;
        }
    }
    return UINT32_MAX;
}

uint32_t FindHostMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                            uint32_t allowed) {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags flags = memory.memoryTypes[i].propertyFlags;
        if ((allowed & (1u << i)) &&
            (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
            (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            return i;
        }
    }
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((allowed & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags &
             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            return i;
        }
    }
    return UINT32_MAX;
}

struct SharedImage {
    VkImage        image;
    VkDeviceMemory memory;
};

struct VulkanApi {
    PFN_vkGetPhysicalDeviceMemoryProperties getMemory;
    PFN_vkCreateImage createImage;
    PFN_vkDestroyImage destroyImage;
    PFN_vkGetImageMemoryRequirements getImageRequirements;
    PFN_vkAllocateMemory allocateMemory;
    PFN_vkFreeMemory freeMemory;
    PFN_vkBindImageMemory bindImageMemory;
    PFN_vkCreateSemaphore createSemaphore;
    PFN_vkDestroySemaphore destroySemaphore;
    PFN_vkImportSemaphoreWin32HandleKHR importSemaphore;
    PFN_vkWaitSemaphores waitSemaphores;
    PFN_vkSignalSemaphore signalSemaphore;
    PFN_vkCreateBuffer createBuffer;
    PFN_vkDestroyBuffer destroyBuffer;
    PFN_vkGetBufferMemoryRequirements getBufferRequirements;
    PFN_vkBindBufferMemory bindBufferMemory;
    PFN_vkCreateFence createFence;
    PFN_vkDestroyFence destroyFence;
    PFN_vkWaitForFences waitForFences;
    PFN_vkResetFences resetFences;
    PFN_vkCreateCommandPool createCommandPool;
    PFN_vkDestroyCommandPool destroyCommandPool;
    PFN_vkAllocateCommandBuffers allocateCommandBuffers;
    PFN_vkBeginCommandBuffer beginCommandBuffer;
    PFN_vkEndCommandBuffer endCommandBuffer;
    PFN_vkQueueSubmit queueSubmit;
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier;
    PFN_vkCmdCopyBufferToImage cmdCopyBufferToImage;
    PFN_vkCmdCopyImageToBuffer cmdCopyImageToBuffer;
    PFN_vkMapMemory mapMemory;
    PFN_vkUnmapMemory unmapMemory;
};

VkResult ImportSharedImage2D(
    VkDevice device, uint32_t width, uint32_t height, uint64_t sharedHandle,
    const VkPhysicalDeviceMemoryProperties& memory, const VulkanApi& api,
    SharedImage* out) {
    VkExternalMemoryImageCreateInfo external;
    ZeroMemory(&external, sizeof(external));
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;

    VkImageCreateInfo imageInfo;
    ZeroMemory(&imageInfo, sizeof(imageInfo));
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.pNext = &external;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    imageInfo.extent.width = width;
    imageInfo.extent.height = height;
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
    VkResult result = api.createImage(device, &imageInfo, NULL, &image);
    if (result != VK_SUCCESS) {
        return result;
    }

    VkMemoryRequirements requirements;
    ZeroMemory(&requirements, sizeof(requirements));
    api.getImageRequirements(device, image, &requirements);
    const uint32_t memoryType = FindMemoryType(memory, requirements.memoryTypeBits);
    if (memoryType == UINT32_MAX) {
        api.destroyImage(device, image, NULL);
        return (VkResult)-3; /* VK_ERROR_INITIALIZATION_FAILED */
    }

    VkMemoryDedicatedAllocateInfo dedicated;
    ZeroMemory(&dedicated, sizeof(dedicated));
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.image = image;

    VkImportMemoryWin32HandleInfoKHR import;
    ZeroMemory(&import, sizeof(import));
    import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    import.pNext = &dedicated;
    import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    import.handle = (HANDLE)(uintptr_t)sharedHandle;

    VkMemoryAllocateInfo allocation;
    ZeroMemory(&allocation, sizeof(allocation));
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.pNext = &import;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType;

    VkDeviceMemory imported = 0;
    result = api.allocateMemory(device, &allocation, NULL, &imported);
    if (result != VK_SUCCESS) {
        api.destroyImage(device, image, NULL);
        return result;
    }

    result = api.bindImageMemory(device, image, imported, 0);
    if (result != VK_SUCCESS) {
        api.freeMemory(device, imported, NULL);
        api.destroyImage(device, image, NULL);
        return result;
    }

    out->image = image;
    out->memory = imported;
    return VK_SUCCESS;
}

VkResult CreateImportedTimelineSemaphore(VkDevice device, uint64_t sharedHandle,
                                         const VulkanApi& api,
                                         VkSemaphore* out) {
    VkSemaphoreTypeCreateInfo typeInfo;
    ZeroMemory(&typeInfo, sizeof(typeInfo));
    typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    typeInfo.initialValue = 0;

    VkSemaphoreCreateInfo semaphoreInfo;
    ZeroMemory(&semaphoreInfo, sizeof(semaphoreInfo));
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    semaphoreInfo.pNext = &typeInfo;

    VkSemaphore semaphore = 0;
    VkResult result = api.createSemaphore(device, &semaphoreInfo, NULL,
                                          &semaphore);
    if (result != VK_SUCCESS) {
        return result;
    }

    VkImportSemaphoreWin32HandleInfoKHR semaphoreImport;
    ZeroMemory(&semaphoreImport, sizeof(semaphoreImport));
    semaphoreImport.sType =
        VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR;
    semaphoreImport.semaphore = semaphore;
    semaphoreImport.handleType =
        VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
    semaphoreImport.handle = (HANDLE)(uintptr_t)sharedHandle;
    result = api.importSemaphore(device, &semaphoreImport);
    if (result != VK_SUCCESS) {
        api.destroySemaphore(device, semaphore, NULL);
        return result;
    }
    *out = semaphore;
    return VK_SUCCESS;
}

bool WaitTimeline(VkDevice device, VkSemaphore semaphore, uint64_t value,
                  uint64_t timeout, const VulkanApi& api, const char* label) {
    VkSemaphoreWaitInfo waitInfo;
    ZeroMemory(&waitInfo, sizeof(waitInfo));
    waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    waitInfo.semaphoreCount = 1;
    waitInfo.pSemaphores = &semaphore;
    waitInfo.pValues = &value;
    const VkResult result = api.waitSemaphores(device, &waitInfo, timeout);
    Log(result == VK_SUCCESS ? EE_LEVEL_INFO : EE_LEVEL_ERROR,
        "dxvkhelperprobe: %s (%llu) -> %s", label,
        (unsigned long long)value, ResultName(result));
    return result == VK_SUCCESS;
}

bool SignalTimeline(VkDevice device, VkSemaphore semaphore, uint64_t value,
                    const VulkanApi& api, const char* label) {
    VkSemaphoreSignalInfo signalInfo;
    ZeroMemory(&signalInfo, sizeof(signalInfo));
    signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    signalInfo.semaphore = semaphore;
    signalInfo.value = value;
    const VkResult result = api.signalSemaphore(device, &signalInfo);
    Log(result == VK_SUCCESS ? EE_LEVEL_INFO : EE_LEVEL_ERROR,
        "dxvkhelperprobe: %s (%llu) -> %s", label,
        (unsigned long long)value, ResultName(result));
    return result == VK_SUCCESS;
}

bool CreateHostBuffer(VkDevice device, VkDeviceSize size,
                      VkBufferUsageFlags usage, const VulkanApi& api,
                      const VkPhysicalDeviceMemoryProperties& memory,
                      VkBuffer* outBuffer, VkDeviceMemory* outMemory) {
    VkBufferCreateInfo bufferInfo;
    ZeroMemory(&bufferInfo, sizeof(bufferInfo));
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buffer = 0;
    VkResult result = api.createBuffer(device, &bufferInfo, NULL, &buffer);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: create buffer -> %s",
            ResultName(result));
        return false;
    }

    VkMemoryRequirements requirements;
    ZeroMemory(&requirements, sizeof(requirements));
    api.getBufferRequirements(device, buffer, &requirements);
    const uint32_t memoryType = FindHostMemoryType(memory,
                                                   requirements.memoryTypeBits);
    if (memoryType == UINT32_MAX) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: no host-visible memory type");
        api.destroyBuffer(device, buffer, NULL);
        return false;
    }

    VkMemoryAllocateInfo allocation;
    ZeroMemory(&allocation, sizeof(allocation));
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType;

    VkDeviceMemory imported = 0;
    result = api.allocateMemory(device, &allocation, NULL, &imported);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: allocate buffer memory -> %s",
            ResultName(result));
        api.destroyBuffer(device, buffer, NULL);
        return false;
    }

    result = api.bindBufferMemory(device, buffer, imported, 0);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: bind buffer -> %s",
            ResultName(result));
        api.freeMemory(device, imported, NULL);
        api.destroyBuffer(device, buffer, NULL);
        return false;
    }

    *outBuffer = buffer;
    *outMemory = imported;
    return true;
}

int ProbeStage() {
    char value[16] = {0};
    if (!GetEnvironmentVariableA("EE_PROBE_STAGE", value, sizeof(value))) {
        return 0;
    }
    return atoi(value);
}

bool RunCopyRoundTrip(VkDevice device, VkQueue queue, uint32_t queueFamily,
                      uint32_t width, uint32_t height,
                      SharedImage input, SharedImage output,
                      VkSemaphore semaphore,
                      const VkPhysicalDeviceMemoryProperties& memory,
                      const VulkanApi& api, ID3D9VkInteropDevice* interop,
                      bool* inputSignaled) {
    *inputSignaled = false;
    const VkImage inputImage = input.image;
    const VkImage outputImage = output.image;
    Log(EE_LEVEL_INFO,
        "dxvkhelperprobe: roundtrip begin in=%llu out=%llu family=%u size=%ux%u",
        (unsigned long long)inputImage, (unsigned long long)outputImage,
        queueFamily, width, height);
    if (!WaitTimeline(device, semaphore, EE_UPSCALER_VALUE_RESOURCES_READY,
                      5000000000ull, api, "timeline wait resources")) {
        return false;
    }

    const VkDeviceSize bytes =
        (VkDeviceSize)width * (VkDeviceSize)height * 8ull; /* RGBA16F */

    VkBuffer staging = 0;
    VkBuffer readback = 0;
    VkDeviceMemory stagingMemory = 0;
    VkDeviceMemory readbackMemory = 0;
    if (!CreateHostBuffer(device, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, api,
                          memory, &staging, &stagingMemory)) {
        return false;
    }
    if (!CreateHostBuffer(device, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, api,
                          memory, &readback, &readbackMemory)) {
        return false;
    }
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip host buffers ready");

    void* mapped = NULL;
    if (api.mapMemory(device, stagingMemory, 0, bytes, 0, &mapped) != VK_SUCCESS ||
        !mapped) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: map staging buffer failed");
        return false;
    }
    uint16_t* source = (uint16_t*)mapped;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t i = (y * width + x) * 4u;
            source[i + 0] = (uint16_t)((x * 64u + y * 3u) & 0x3FFFu);
            source[i + 1] = (uint16_t)((y * 64u + x * 5u) & 0x3FFFu);
            source[i + 2] = (uint16_t)((x ^ y) & 0x3FFFu);
            source[i + 3] = 0x3C00u; /* 1.0h */
        }
    }

    VkCommandPool pool = 0;
    VkCommandPoolCreateInfo poolInfo;
    ZeroMemory(&poolInfo, sizeof(poolInfo));
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.queueFamilyIndex = queueFamily;
    VkResult result = api.createCommandPool(device, &poolInfo, NULL, &pool);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: create command pool -> %s",
            ResultName(result));
        return false;
    }

    VkCommandBuffer commandBuffers[2] = {0, 0};
    VkCommandBufferAllocateInfo allocateInfo;
    ZeroMemory(&allocateInfo, sizeof(allocateInfo));
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = pool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1;
    /* Allocate one at a time: some 32-bit drivers write a narrower handle than
       sizeof(VkCommandBuffer), so a two-element array would pack them. */
    result = api.allocateCommandBuffers(device, &allocateInfo,
                                        &commandBuffers[0]);
    if (result == VK_SUCCESS) {
        result = api.allocateCommandBuffers(device, &allocateInfo,
                                            &commandBuffers[1]);
    }
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: allocate command buffers -> %s",
            ResultName(result));
        api.destroyCommandPool(device, pool, NULL);
        return false;
    }

    VkFenceCreateInfo fenceInfo;
    ZeroMemory(&fenceInfo, sizeof(fenceInfo));
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = 0;
    result = api.createFence(device, &fenceInfo, NULL, &fence);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: create fence -> %s",
            ResultName(result));
        api.destroyCommandPool(device, pool, NULL);
        return false;
    }

    VkImageSubresourceRange range;
    ZeroMemory(&range, sizeof(range));
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1;
    range.layerCount = 1;
    Log(EE_LEVEL_INFO,
        "dxvkhelperprobe: roundtrip command ready pool=%llu cb0=%llu cb1=%llu "
        "fence=%llu range=%u/%u/%u/%u/%u",
        (unsigned long long)pool, (unsigned long long)commandBuffers[0],
        (unsigned long long)commandBuffers[1], (unsigned long long)fence,
        range.aspectMask, range.baseMipLevel, range.levelCount,
        range.baseArrayLayer, range.layerCount);

    VkBufferImageCopy region;
    ZeroMemory(&region, sizeof(region));
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = width;
    region.imageExtent.height = height;
    region.imageExtent.depth = 1;

    /* Pass 1: acquire input, upload the pattern, release input and output to
       the external (D3D12) queue family. */
    const int stage = ProbeStage();
    VkCommandBufferBeginInfo beginInfo;
    ZeroMemory(&beginInfo, sizeof(beginInfo));
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip pre-begin stage %d", stage);
    result = api.beginCommandBuffer(commandBuffers[0], &beginInfo);
    Log(EE_LEVEL_INFO,
        "dxvkhelperprobe: roundtrip begin cb=%llu info=%p -> %s",
        (unsigned long long)commandBuffers[0], (void*)&beginInfo,
        ResultName(result));    if (result == VK_SUCCESS) {
        Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip upload begin OK");
        VkImageMemoryBarrier barriers[3];
        ZeroMemory(barriers, sizeof(barriers));

        barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barriers[0].srcAccessMask = 0;
        barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barriers[0].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barriers[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        barriers[0].dstQueueFamilyIndex = queueFamily;
        barriers[0].image = inputImage;
        barriers[0].subresourceRange = range;

        barriers[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barriers[1].srcAccessMask = 0;
        barriers[1].dstAccessMask = 0;
        barriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barriers[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[1].srcQueueFamilyIndex = queueFamily;
        barriers[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        barriers[1].image = outputImage;
        barriers[1].subresourceRange = range;

        Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip barriers assigned");
        Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip barrier stage %d", stage);
        if (stage == 1) {
            /* Same-family transition only: isolates the external ownership. */
            VkImageMemoryBarrier plain = barriers[0];
            plain.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            plain.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            api.cmdPipelineBarrier(commandBuffers[0],
                                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                   0, NULL, 0, NULL, 1, &plain);
        } else if (stage == 2) {
            /* Acquire input only; skip the output release. */
            api.cmdPipelineBarrier(commandBuffers[0],
                                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                   0, NULL, 0, NULL, 1, &barriers[0]);
        } else if (stage == 3 || stage == 4) {
            Log(EE_LEVEL_INFO, "dxvkhelperprobe: stage %d skips barrier", stage);
        } else {
            api.cmdPipelineBarrier(commandBuffers[0],
                                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                                   0, NULL, 0, NULL, 2, barriers);
        }
        Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip barrier1 done");
        if (stage != 4) {
            api.cmdCopyBufferToImage(commandBuffers[0], staging, inputImage,
                                     VK_IMAGE_LAYOUT_GENERAL, 1,
                                     &region);
            Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip copy to image done");

            barriers[2].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barriers[2].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barriers[2].dstAccessMask = 0;
            barriers[2].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            barriers[2].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            barriers[2].srcQueueFamilyIndex = queueFamily;
            barriers[2].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            barriers[2].image = inputImage;
            barriers[2].subresourceRange = range;

            api.cmdPipelineBarrier(commandBuffers[0],
                                   VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                                   0, NULL, 0, NULL, 1, &barriers[2]);
            Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip barrier2 done");
        }
        result = api.endCommandBuffer(commandBuffers[0]);
        Log(result == VK_SUCCESS ? EE_LEVEL_INFO : EE_LEVEL_ERROR,
            "dxvkhelperprobe: roundtrip upload record -> %s",
            ResultName(result));
    }
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: record upload -> %s",
            ResultName(result));
        return false;
    }

    VkSubmitInfo submit;
    ZeroMemory(&submit, sizeof(submit));
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commandBuffers[0];
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip about to submit upload");
    interop->LockSubmissionQueue();
    result = api.queueSubmit(queue, 1, &submit, fence);
    interop->ReleaseSubmissionQueue();
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: submit upload -> %s",
            ResultName(result));
        return false;
    }
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip upload submitted");
    result = api.waitForFences(device, 1, &fence, 1, 10000000000ull);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: upload fence -> %s",
            ResultName(result));
        return false;
    }
    api.resetFences(device, 1, &fence);
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip upload complete");

    if (!SignalTimeline(device, semaphore, EE_UPSCALER_VALUE_INPUT_READY, api,
                        "timeline signal input ready")) {
        return false;
    }
    *inputSignaled = true;
    if (!WaitTimeline(device, semaphore, EE_UPSCALER_VALUE_OUTPUT_READY,
                      10000000000ull, api, "timeline wait output ready")) {
        return false;
    }
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip output ready");

    /* Pass 2: acquire the helper's output and copy it to the readback buffer. */
    result = api.beginCommandBuffer(commandBuffers[1], &beginInfo);
    if (result == VK_SUCCESS) {
        VkImageMemoryBarrier acquire;
        ZeroMemory(&acquire, sizeof(acquire));
        acquire.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        acquire.srcAccessMask = 0;
        acquire.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        acquire.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        acquire.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        acquire.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        acquire.dstQueueFamilyIndex = queueFamily;
        acquire.image = outputImage;
        acquire.subresourceRange = range;

        api.cmdPipelineBarrier(commandBuffers[1],
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                               0, NULL, 0, NULL, 1, &acquire);
        api.cmdCopyImageToBuffer(commandBuffers[1], outputImage,
                                 VK_IMAGE_LAYOUT_GENERAL, readback,
                                 1, &region);
        result = api.endCommandBuffer(commandBuffers[1]);
        Log(result == VK_SUCCESS ? EE_LEVEL_INFO : EE_LEVEL_ERROR,
            "dxvkhelperprobe: roundtrip readback record -> %s",
            ResultName(result));
    }
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: record readback -> %s",
            ResultName(result));
        return false;
    }

    submit.pCommandBuffers = &commandBuffers[1];
    interop->LockSubmissionQueue();
    result = api.queueSubmit(queue, 1, &submit, fence);
    interop->ReleaseSubmissionQueue();
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: submit readback -> %s",
            ResultName(result));
        return false;
    }
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip readback submitted");
    result = api.waitForFences(device, 1, &fence, 1, 10000000000ull);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: readback fence -> %s",
            ResultName(result));
        return false;
    }
    api.resetFences(device, 1, &fence);
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: roundtrip readback complete");

    void* readMapped = NULL;    if (api.mapMemory(device, readbackMemory, 0, bytes, 0, &readMapped) !=
            VK_SUCCESS || !readMapped) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: map readback buffer failed");
        return false;
    }
    const uint16_t* destination = (const uint16_t*)readMapped;
    uint32_t mismatches = 0;
    uint32_t firstIndex = 0;
    for (uint32_t i = 0; i < width * height * 4u; ++i) {
        if (destination[i] != source[i]) {
            if (mismatches == 0) {
                firstIndex = i;
            }
            ++mismatches;
        }
    }
    api.unmapMemory(device, readbackMemory);
    api.unmapMemory(device, stagingMemory);

    Log(mismatches == 0 ? EE_LEVEL_INFO : EE_LEVEL_ERROR,
        "dxvkhelperprobe: copy compare mismatches=%u%s",
        mismatches,
        mismatches ? " (data not copied correctly)" : "");
    if (mismatches) {
        const uint32_t pixel = firstIndex / 4u;
        Log(EE_LEVEL_ERROR,
            "dxvkhelperprobe: first mismatch word %u pixel (%u,%u) "
            "expected 0x%04X got 0x%04X",
            firstIndex, pixel % width, pixel / width,
            source[firstIndex], destination[firstIndex]);
    }

    api.destroyFence(device, fence, NULL);
    api.destroyCommandPool(device, pool, NULL);
    api.destroyBuffer(device, readback, NULL);
    api.destroyBuffer(device, staging, NULL);
    api.freeMemory(device, readbackMemory, NULL);
    api.freeMemory(device, stagingMemory, NULL);
    return mismatches == 0;
}

void Probe(IDirect3DDevice9* d3dDevice) {
    if (g_probed || !d3dDevice) {
        return;
    }
    g_probed = true;

    ID3D9VkInteropDevice* interop = NULL;
    const HRESULT query = d3dDevice->QueryInterface(
        kIID_ID3D9VkInteropDevice, reinterpret_cast<void**>(&interop));
    if (FAILED(query) || !interop) {
        Log(EE_LEVEL_ERROR,
            "dxvkhelperprobe: interop device unavailable (0x%08X)",
            (unsigned)query);
        return;
    }

    VkInstance instance = NULL;
    VkPhysicalDevice physical = NULL;
    VkDevice device = NULL;
    interop->GetVulkanHandles(&instance, &physical, &device);
    void* queueRaw = NULL;
    uint32_t queueIndex = 0;
    uint32_t queueFamily = 0;
    interop->GetSubmissionQueue(&queueRaw, &queueIndex, &queueFamily);
    if (!instance || !physical || !device) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: no Vulkan handles");
        interop->Release();
        return;
    }
    Log(EE_LEVEL_INFO,
        "dxvkhelperprobe: Vulkan queue %p index %u family %u",
        queueRaw, queueIndex, queueFamily);

    char gamePath[MAX_PATH] = {0};
    GetModuleFileNameA(NULL, gamePath, MAX_PATH);
    char* slash = strrchr(gamePath, '\\');
    if (slash) {
        *slash = '\0';
    }
    char helperPath[MAX_PATH];
    _snprintf_s(helperPath, sizeof(helperPath), _TRUNCATE,
                "%s\\EnslavedEnhanced\\upscaler\\helper.exe", gamePath);
    if (GetFileAttributesA(helperPath) == INVALID_FILE_ATTRIBUTES) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: helper not found at %s", helperPath);
        return;
    }

    STARTUPINFOA startup;
    ZeroMemory(&startup, sizeof(startup));
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process;
    ZeroMemory(&process, sizeof(process));
    if (!CreateProcessA(helperPath, NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, gamePath, &startup, &process)) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: CreateProcess failed %lu",
            (unsigned long)GetLastError());
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: helper started (%s)", helperPath);

    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 50; ++attempt) {
        pipe = CreateFileA(EE_UPSCALER_PIPE_NAME,
                           GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, 0, NULL);
        if (pipe != INVALID_HANDLE_VALUE) {
            break;
        }
        Sleep(100);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: pipe connect failed %lu",
            (unsigned long)GetLastError());
        return;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(pipe, &mode, NULL, NULL);

    EEUpscalerHello hello = {};
    hello.magic = EE_UPSCALER_MAGIC;
    hello.version = EE_UPSCALER_VERSION;
    hello.width = 256;
    hello.height = 256;
    hello.format = EE_UPSCALER_FORMAT_RGBA16F;
    hello.gamePid = GetCurrentProcessId();
    if (!WritePipe(pipe, &hello, sizeof(hello))) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: hello write failed");
        CloseHandle(pipe);
        return;
    }

    EEUpscalerShared shared = {};
    if (!ReadPipe(pipe, &shared, sizeof(shared)) ||
        shared.magic != EE_UPSCALER_MAGIC ||
        shared.version != EE_UPSCALER_VERSION ||
        !shared.inputTextureHandle || !shared.outputTextureHandle ||
        !shared.fenceHandle) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: shared read failed");
        CloseHandle(pipe);
        return;
    }
    Log(EE_LEVEL_INFO,
        "dxvkhelperprobe: shared %ux%u format %u in=%llu out=%llu fence=%llu "
        "adapter=%s",
        shared.width, shared.height, shared.format,
        (unsigned long long)shared.inputTextureHandle,
        (unsigned long long)shared.outputTextureHandle,
        (unsigned long long)shared.fenceHandle, shared.adapterName);

    HMODULE vulkan = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr getInstanceProc = vulkan
        ? (PFN_vkGetInstanceProcAddr)GetProcAddress(vulkan, "vkGetInstanceProcAddr")
        : NULL;
    if (!getInstanceProc) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: vkGetInstanceProcAddr missing");
        CloseHandle(pipe);
        return;
    }
    PFN_vkGetDeviceProcAddr getDeviceProc =
        (PFN_vkGetDeviceProcAddr)getInstanceProc(instance, "vkGetDeviceProcAddr");
    if (!getDeviceProc) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: vkGetDeviceProcAddr missing");
        CloseHandle(pipe);
        return;
    }

    VulkanApi api;
    ZeroMemory(&api, sizeof(api));
    api.getMemory = (PFN_vkGetPhysicalDeviceMemoryProperties)
        getInstanceProc(instance, "vkGetPhysicalDeviceMemoryProperties");
    api.createImage =
        (PFN_vkCreateImage)getDeviceProc(device, "vkCreateImage");
    api.destroyImage =
        (PFN_vkDestroyImage)getDeviceProc(device, "vkDestroyImage");
    api.getImageRequirements = (PFN_vkGetImageMemoryRequirements)
        getDeviceProc(device, "vkGetImageMemoryRequirements");
    api.allocateMemory =
        (PFN_vkAllocateMemory)getDeviceProc(device, "vkAllocateMemory");
    api.freeMemory =
        (PFN_vkFreeMemory)getDeviceProc(device, "vkFreeMemory");
    api.bindImageMemory =
        (PFN_vkBindImageMemory)getDeviceProc(device, "vkBindImageMemory");
    api.createSemaphore =
        (PFN_vkCreateSemaphore)getDeviceProc(device, "vkCreateSemaphore");
    api.destroySemaphore =
        (PFN_vkDestroySemaphore)getDeviceProc(device, "vkDestroySemaphore");
    api.importSemaphore = (PFN_vkImportSemaphoreWin32HandleKHR)
        getDeviceProc(device, "vkImportSemaphoreWin32HandleKHR");
    api.waitSemaphores =
        (PFN_vkWaitSemaphores)getDeviceProc(device, "vkWaitSemaphores");
    api.signalSemaphore =
        (PFN_vkSignalSemaphore)getDeviceProc(device, "vkSignalSemaphore");
    api.createBuffer =
        (PFN_vkCreateBuffer)getDeviceProc(device, "vkCreateBuffer");
    api.destroyBuffer =
        (PFN_vkDestroyBuffer)getDeviceProc(device, "vkDestroyBuffer");
    api.getBufferRequirements = (PFN_vkGetBufferMemoryRequirements)
        getDeviceProc(device, "vkGetBufferMemoryRequirements");
    api.bindBufferMemory =
        (PFN_vkBindBufferMemory)getDeviceProc(device, "vkBindBufferMemory");
    api.createFence =
        (PFN_vkCreateFence)getDeviceProc(device, "vkCreateFence");
    api.destroyFence =
        (PFN_vkDestroyFence)getDeviceProc(device, "vkDestroyFence");
    api.waitForFences =
        (PFN_vkWaitForFences)getDeviceProc(device, "vkWaitForFences");
    api.resetFences =
        (PFN_vkResetFences)getDeviceProc(device, "vkResetFences");
    api.createCommandPool =
        (PFN_vkCreateCommandPool)getDeviceProc(device, "vkCreateCommandPool");
    api.destroyCommandPool = (PFN_vkDestroyCommandPool)
        getDeviceProc(device, "vkDestroyCommandPool");
    api.allocateCommandBuffers = (PFN_vkAllocateCommandBuffers)
        getDeviceProc(device, "vkAllocateCommandBuffers");
    api.beginCommandBuffer = (PFN_vkBeginCommandBuffer)
        getDeviceProc(device, "vkBeginCommandBuffer");
    api.endCommandBuffer = (PFN_vkEndCommandBuffer)
        getDeviceProc(device, "vkEndCommandBuffer");
    api.queueSubmit =
        (PFN_vkQueueSubmit)getDeviceProc(device, "vkQueueSubmit");
    api.cmdPipelineBarrier = (PFN_vkCmdPipelineBarrier)
        getDeviceProc(device, "vkCmdPipelineBarrier");
    api.cmdCopyBufferToImage = (PFN_vkCmdCopyBufferToImage)
        getDeviceProc(device, "vkCmdCopyBufferToImage");
    api.cmdCopyImageToBuffer = (PFN_vkCmdCopyImageToBuffer)
        getDeviceProc(device, "vkCmdCopyImageToBuffer");
    api.mapMemory =
        (PFN_vkMapMemory)getDeviceProc(device, "vkMapMemory");
    api.unmapMemory =
        (PFN_vkUnmapMemory)getDeviceProc(device, "vkUnmapMemory");

    if (!api.getMemory || !api.createImage || !api.destroyImage ||
        !api.getImageRequirements || !api.allocateMemory || !api.freeMemory ||
        !api.bindImageMemory || !api.createSemaphore || !api.destroySemaphore ||
        !api.importSemaphore || !api.waitSemaphores || !api.signalSemaphore ||
        !api.createBuffer || !api.destroyBuffer ||
        !api.getBufferRequirements || !api.bindBufferMemory ||
        !api.createFence || !api.destroyFence || !api.waitForFences ||
        !api.resetFences || !api.createCommandPool ||
        !api.destroyCommandPool || !api.allocateCommandBuffers ||
        !api.beginCommandBuffer || !api.endCommandBuffer || !api.queueSubmit ||
        !api.cmdPipelineBarrier || !api.cmdCopyBufferToImage ||
        !api.cmdCopyImageToBuffer || !api.mapMemory || !api.unmapMemory) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: required Vulkan entry points missing");
        CloseHandle(pipe);
        return;
    }

    VkPhysicalDeviceMemoryProperties memory;
    ZeroMemory(&memory, sizeof(memory));
    api.getMemory(physical, &memory);

    SharedImage input = {};
    SharedImage output = {};
    VkResult result = ImportSharedImage2D(device, shared.width, shared.height,
                                          shared.inputTextureHandle, memory, api,
                                          &input);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: import input image -> %s",
            ResultName(result));
        CloseHandle((HANDLE)(uintptr_t)shared.inputTextureHandle);
        CloseHandle((HANDLE)(uintptr_t)shared.outputTextureHandle);
        CloseHandle((HANDLE)(uintptr_t)shared.fenceHandle);
        CloseHandle(pipe);
        return;
    }

    result = ImportSharedImage2D(device, shared.width, shared.height,
                                 shared.outputTextureHandle, memory, api,
                                 &output);
    if (result != VK_SUCCESS) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: import output image -> %s",
            ResultName(result));
        api.freeMemory(device, input.memory, NULL);
        api.destroyImage(device, input.image, NULL);
        CloseHandle((HANDLE)(uintptr_t)shared.inputTextureHandle);
        CloseHandle((HANDLE)(uintptr_t)shared.outputTextureHandle);
        CloseHandle((HANDLE)(uintptr_t)shared.fenceHandle);
        CloseHandle(pipe);
        return;
    }

    VkSemaphore semaphore = 0;
    result = CreateImportedTimelineSemaphore(device, shared.fenceHandle, api,
                                             &semaphore);
    Log(result == VK_SUCCESS ? EE_LEVEL_INFO : EE_LEVEL_ERROR,
        "dxvkhelperprobe: fence import -> %s", ResultName(result));

    Log(EE_LEVEL_INFO,
        "dxvkhelperprobe: image import OK (%ux%u) input=%llu output=%llu",
        shared.width, shared.height,
        (unsigned long long)input.image, (unsigned long long)output.image);

    bool inputSignaled = false;
    bool roundTrip = false;
    if (result == VK_SUCCESS && semaphore) {
        roundTrip = RunCopyRoundTrip(device, (VkQueue)queueRaw, queueFamily,
                                     shared.width, shared.height, input,
                                     output, semaphore, memory, api, interop,
                                     &inputSignaled);
        if (!inputSignaled) {
            /* The helper may still be waiting for INPUT_READY; release it and
               let its copy finish before the images are torn down. */
            SignalTimeline(device, semaphore, EE_UPSCALER_VALUE_INPUT_READY,
                           api, "timeline signal input ready (cleanup)");
            WaitTimeline(device, semaphore, EE_UPSCALER_VALUE_OUTPUT_READY,
                         5000000000ull, api, "timeline wait output (cleanup)");
        }
        SignalTimeline(device, semaphore, EE_UPSCALER_VALUE_FINISHED, api,
                       "timeline signal finished");
    }
    Log(roundTrip ? EE_LEVEL_INFO : EE_LEVEL_ERROR,
        "dxvkhelperprobe: zero-upscale copy round trip %s",
        roundTrip ? "OK" : "FAILED");

    /* The import has duplicated the handles into the driver. */
    CloseHandle((HANDLE)(uintptr_t)shared.inputTextureHandle);
    CloseHandle((HANDLE)(uintptr_t)shared.outputTextureHandle);
    CloseHandle((HANDLE)(uintptr_t)shared.fenceHandle);

    if (semaphore) {
        api.destroySemaphore(device, semaphore, NULL);
    }
    api.freeMemory(device, output.memory, NULL);
    api.destroyImage(device, output.image, NULL);
    api.freeMemory(device, input.memory, NULL);
    api.destroyImage(device, input.image, NULL);
    interop->Release();

    EEUpscalerDone done = {};
    done.magic = EE_UPSCALER_MAGIC;
    done.version = EE_UPSCALER_VERSION;
    WritePipe(pipe, &done, sizeof(done));
    CloseHandle(pipe);
}

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(
    IDirect3D9* self, UINT adapter, D3DDEVTYPE type, HWND window,
    DWORD behaviour, D3DPRESENT_PARAMETERS* parameters,
    IDirect3DDevice9** device) {
    if (!g_realCreateDevice) {
        return D3DERR_INVALIDCALL;
    }
    const HRESULT result = g_realCreateDevice(self, adapter, type, window,
                                              behaviour, parameters, device);
    if (SUCCEEDED(result) && device && *device) {
        Probe(*device);
    }
    return result;
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    IDirect3D9* direct3d = g_realDirect3DCreate9
        ? g_realDirect3DCreate9(sdkVersion) : NULL;
    if (!direct3d) {
        return NULL;
    }
    void** vtable = *(void***)direct3d;
    if (vtable && vtable[kVtableCreateDevice] != (void*)&CreateDeviceDetour) {
        g_realCreateDevice = (CreateDeviceFn)hook::PatchVtable(
            vtable, kVtableCreateDevice, (void*)&CreateDeviceDetour);
    }
    return direct3d;
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(
    const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    void* previous = hook::PatchIat(mainModule, "d3d9.dll",
                                    "Direct3DCreate9",
                                    (void*)&Direct3DCreate9Detour);
    if (!previous) {
        Log(EE_LEVEL_ERROR, "dxvkhelperprobe: Direct3DCreate9 not found");
        return 0;
    }
    g_realDirect3DCreate9 = (Direct3DCreate9Fn)previous;
    Log(EE_LEVEL_INFO, "dxvkhelperprobe: Direct3DCreate9 hooked");
    return 1;
}
