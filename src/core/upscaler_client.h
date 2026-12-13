/* ---------------------------------------------------------------------------
   Enslaved Enhanced - 32-bit upscaler client (DXVK interop)
   ---------------------------------------------------------------------------
   Header-only helper that speaks to the 64-bit D3D12 helper and moves a game
   texture through the shared RGBA16F input/output pair. The copy sequence is
   the one DLSS-IV uses (source: source/transport/DlssIvTransport.h, MIT):

     - FlushRenderingCommands so DXVK's scene commands reach the queue;
     - barrier the game image to TRANSFER_SRC (or keep GENERAL);
     - copy it into the shared input (GENERAL), which is then released to
       VK_QUEUE_FAMILY_EXTERNAL;
     - the helper copies input -> output on its D3D12 queue;
     - acquire the output, copy it back / read it back, still in GENERAL;
     - barrier the game image back to the layout DXVK held.

   ABI note: `VkCommandBuffer` is a dispatchable (pointer-sized) handle; the
   rest of the non-dispatchable handles are 8-byte values on 32-bit. Typing
   `VkCommandBuffer` as uint64_t shifts the next argument and crashes
   nvoglv32.dll. Keep it `uintptr_t`.

   Include this once from a single .cpp; every function is inline.
   --------------------------------------------------------------------------- */
#ifndef EE_UPSCALER_CLIENT_H
#define EE_UPSCALER_CLIENT_H

#include <windows.h>
#include <tlhelp32.h>
#include <d3d9.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "core/upscaler_protocol.h"

namespace ee_upscaler {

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
typedef uint32_t VkImageUsageFlagBits;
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
typedef uint64_t VkCommandPool;
typedef uintptr_t VkCommandBuffer;   /* dispatchable: pointer-sized */
typedef uint64_t VkFence;
typedef struct VkInstance_T*       VkInstance;
typedef struct VkPhysicalDevice_T* VkPhysicalDevice;
typedef struct VkDevice_T*         VkDevice;
typedef struct VkQueue_T*          VkQueue;

#define EE_VKAPI __stdcall
constexpr VkResult VK_SUCCESS = 0;

constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14u;
constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5u;
constexpr VkStructureType VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO = 9u;
constexpr VkStructureType VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO = 1000207002u;
constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO = 1000127001u;
constexpr VkStructureType VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO = 1000072001u;
constexpr VkStructureType VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR = 1000073000u;
constexpr VkStructureType VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR = 1000078000u;
constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO = 39u;
constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO = 40u;
constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO = 42u;
constexpr VkStructureType VK_STRUCTURE_TYPE_SUBMIT_INFO = 4u;
constexpr VkStructureType VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO = 1000207004u;
constexpr VkStructureType VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO = 1000207005u;
constexpr VkStructureType VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO = 1000207003u;
constexpr VkStructureType VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 12u;
constexpr VkStructureType VK_STRUCTURE_TYPE_FENCE_CREATE_INFO = 8u;
constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER = 45u;

constexpr VkImageType VK_IMAGE_TYPE_2D = 1u;
constexpr VkImageTiling VK_IMAGE_TILING_OPTIMAL = 0u;
constexpr VkSharingMode VK_SHARING_MODE_EXCLUSIVE = 0u;
constexpr VkImageLayout VK_IMAGE_LAYOUT_UNDEFINED = 0u;
constexpr VkImageLayout VK_IMAGE_LAYOUT_GENERAL = 1u;
constexpr VkImageLayout VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6u;
constexpr VkImageLayout VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7u;
constexpr VkSampleCountFlagBits VK_SAMPLE_COUNT_1_BIT = 1u;
constexpr VkImageUsageFlags VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 0x00000001u;
constexpr VkImageUsageFlags VK_IMAGE_USAGE_TRANSFER_DST_BIT = 0x00000002u;
constexpr VkImageUsageFlags VK_IMAGE_USAGE_SAMPLED_BIT = 0x00000004u;
constexpr VkImageUsageFlags VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 0x00000010u;
constexpr VkMemoryPropertyFlags VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 0x00000001u;
constexpr VkMemoryPropertyFlags VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT = 0x00000002u;
constexpr VkMemoryPropertyFlags VK_MEMORY_PROPERTY_HOST_COHERENT_BIT = 0x00000004u;
constexpr VkExternalMemoryHandleTypeFlagBits VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT = 0x00000040u;
constexpr uint32_t VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT = 0x00000008u;
constexpr VkSemaphoreType VK_SEMAPHORE_TYPE_TIMELINE = 1u;
constexpr VkFormat VK_FORMAT_R16G16B16A16_SFLOAT = 97u;
constexpr VkFormat VK_FORMAT_R32_SFLOAT = 100u;
constexpr VkFormat VK_FORMAT_R16G16_SFLOAT = 103u;
constexpr VkFormat VK_FORMAT_D24_UNORM_S8_UINT = 129u;
constexpr VkFormat VK_FORMAT_R8G8B8A8_UNORM = 37u;
constexpr VkFormat VK_FORMAT_B8G8R8A8_UNORM = 44u;
constexpr uint32_t VK_QUEUE_FAMILY_EXTERNAL = 0xFFFFFFFEu;
constexpr uint32_t VK_QUEUE_FAMILY_IGNORED = 0xFFFFFFFFu;
constexpr VkImageAspectFlags VK_IMAGE_ASPECT_COLOR_BIT = 0x00000001u;
constexpr VkImageAspectFlags VK_IMAGE_ASPECT_DEPTH_BIT = 0x00000002u;
constexpr VkImageAspectFlags VK_IMAGE_ASPECT_STENCIL_BIT = 0x00000004u;
constexpr VkBufferUsageFlags VK_BUFFER_USAGE_TRANSFER_SRC_BIT = 0x00000001u;
constexpr VkBufferUsageFlags VK_BUFFER_USAGE_TRANSFER_DST_BIT = 0x00000002u;
constexpr VkAccessFlags VK_ACCESS_TRANSFER_READ_BIT = 0x00000800u;
constexpr VkAccessFlags VK_ACCESS_TRANSFER_WRITE_BIT = 0x00001000u;
constexpr VkAccessFlags VK_ACCESS_MEMORY_READ_BIT = 0x00008000u;
constexpr VkAccessFlags VK_ACCESS_MEMORY_WRITE_BIT = 0x00010000u;
constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT = 0x00000001u;
constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_TRANSFER_BIT = 0x00001000u;
constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_ALL_COMMANDS_BIT = 0x00010000u;
constexpr uint32_t VK_COMMAND_BUFFER_LEVEL_PRIMARY = 0u;
constexpr VkFlags VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT = 0x00000002u;

constexpr uint32_t VK_MAX_MEMORY_TYPES = 32u;
constexpr uint32_t VK_MAX_MEMORY_HEAPS = 16u;

typedef struct VkExtent3D { uint32_t width, height, depth; } VkExtent3D;
typedef struct VkOffset3D { int32_t x, y, z; } VkOffset3D;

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
    VkStructureType    sType;
    const void*        pNext;
    VkSemaphore        semaphore;
    VkSemaphoreImportFlags flags;
    uint32_t           handleType;
    HANDLE             handle;
    const wchar_t*     name;
} VkImportSemaphoreWin32HandleInfoKHR;

typedef struct VkCommandPoolCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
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
    VkFlags         flags;
    const void*     pInheritanceInfo;
} VkCommandBufferBeginInfo;

typedef struct VkSubmitInfo {
    VkStructureType        sType;
    const void*            pNext;
    uint32_t               waitSemaphoreCount;
    const VkSemaphore*     pWaitSemaphores;
    const VkPipelineStageFlags* pWaitDstStageMask;
    uint32_t               commandBufferCount;
    const VkCommandBuffer* pCommandBuffers;
    uint32_t               signalSemaphoreCount;
    const VkSemaphore*     pSignalSemaphores;
} VkSubmitInfo;

/* Used to carry timeline values for the shared external semaphore. The game
   signals input-ready when the scene copy lands and waits for output-ready
   before the home copy, entirely on the Vulkan queue. */
typedef struct VkTimelineSemaphoreSubmitInfo {
    VkStructureType    sType;
    const void*        pNext;
    uint32_t           waitSemaphoreValueCount;
    const uint64_t*    pWaitSemaphoreValues;
    uint32_t           signalSemaphoreValueCount;
    const uint64_t*    pSignalSemaphoreValues;
} VkTimelineSemaphoreSubmitInfo;

typedef struct VkSemaphoreWaitInfo {
    VkStructureType    sType;
    const void*        pNext;
    VkFlags            flags;
    uint32_t           semaphoreCount;
    const VkSemaphore* pSemaphores;
    const uint64_t*    pValues;
} VkSemaphoreWaitInfo;

typedef struct VkSemaphoreSignalInfo {
    VkStructureType sType;
    const void*     pNext;
    VkSemaphore     semaphore;
    uint64_t        value;
} VkSemaphoreSignalInfo;

typedef struct VkBufferCreateInfo {
    VkStructureType    sType;
    const void*        pNext;
    VkBufferCreateFlags flags;
    VkDeviceSize       size;
    VkBufferUsageFlags usage;
    VkSharingMode      sharingMode;
    uint32_t           queueFamilyIndexCount;
    const uint32_t*    pQueueFamilyIndices;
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

typedef struct VkImageCopy {
    VkImageSubresourceLayers srcSubresource;
    VkOffset3D               srcOffset;
    VkImageSubresourceLayers dstSubresource;
    VkOffset3D               dstOffset;
    VkExtent3D               extent;
} VkImageCopy;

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

typedef void* (EE_VKAPI *PFN_vkGetInstanceProcAddr)(VkInstance, const char*);
typedef void* (EE_VKAPI *PFN_vkGetDeviceProcAddr)(VkDevice, const char*);
typedef void (EE_VKAPI *PFN_vkGetPhysicalDeviceMemoryProperties)(
    VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
typedef VkResult (EE_VKAPI *PFN_vkCreateImage)(
    VkDevice, const VkImageCreateInfo*, const void*, VkImage*);
typedef void (EE_VKAPI *PFN_vkDestroyImage)(VkDevice, VkImage, const void*);
typedef void (EE_VKAPI *PFN_vkGetImageMemoryRequirements)(
    VkDevice, VkImage, VkMemoryRequirements*);
typedef VkResult (EE_VKAPI *PFN_vkAllocateMemory)(
    VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*);
typedef void (EE_VKAPI *PFN_vkFreeMemory)(VkDevice, VkDeviceMemory, const void*);
typedef VkResult (EE_VKAPI *PFN_vkBindImageMemory)(
    VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);
typedef VkResult (EE_VKAPI *PFN_vkCreateSemaphore)(
    VkDevice, const VkSemaphoreCreateInfo*, const void*, VkSemaphore*);
typedef void (EE_VKAPI *PFN_vkDestroySemaphore)(VkDevice, VkSemaphore, const void*);
typedef VkResult (EE_VKAPI *PFN_vkImportSemaphoreWin32HandleKHR)(
    VkDevice, const VkImportSemaphoreWin32HandleInfoKHR*);
typedef VkResult (EE_VKAPI *PFN_vkWaitSemaphores)(
    VkDevice, const VkSemaphoreWaitInfo*, uint64_t);
typedef VkResult (EE_VKAPI *PFN_vkSignalSemaphore)(
    VkDevice, const VkSemaphoreSignalInfo*);
typedef VkResult (EE_VKAPI *PFN_vkCreateBuffer)(
    VkDevice, const VkBufferCreateInfo*, const void*, VkBuffer*);
typedef void (EE_VKAPI *PFN_vkDestroyBuffer)(VkDevice, VkBuffer, const void*);
typedef void (EE_VKAPI *PFN_vkGetBufferMemoryRequirements)(
    VkDevice, VkBuffer, VkMemoryRequirements*);
typedef VkResult (EE_VKAPI *PFN_vkBindBufferMemory)(
    VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
typedef VkResult (EE_VKAPI *PFN_vkCreateFence)(
    VkDevice, const VkFenceCreateInfo*, const void*, VkFence*);
typedef void (EE_VKAPI *PFN_vkDestroyFence)(VkDevice, VkFence, const void*);
typedef VkResult (EE_VKAPI *PFN_vkWaitForFences)(
    VkDevice, uint32_t, const VkFence*, uint32_t, uint64_t);
typedef VkResult (EE_VKAPI *PFN_vkResetFences)(
    VkDevice, uint32_t, const VkFence*);
typedef VkResult (EE_VKAPI *PFN_vkResetCommandBuffer)(VkCommandBuffer, VkFlags);
typedef VkResult (EE_VKAPI *PFN_vkCreateCommandPool)(
    VkDevice, const VkCommandPoolCreateInfo*, const void*, VkCommandPool*);
typedef void (EE_VKAPI *PFN_vkDestroyCommandPool)(VkDevice, VkCommandPool, const void*);
typedef VkResult (EE_VKAPI *PFN_vkAllocateCommandBuffers)(
    VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
typedef VkResult (EE_VKAPI *PFN_vkBeginCommandBuffer)(
    VkCommandBuffer, const VkCommandBufferBeginInfo*);
typedef VkResult (EE_VKAPI *PFN_vkEndCommandBuffer)(VkCommandBuffer);
typedef VkResult (EE_VKAPI *PFN_vkQueueSubmit)(
    VkQueue, uint32_t, const VkSubmitInfo*, VkFence);
typedef void (EE_VKAPI *PFN_vkCmdPipelineBarrier)(
    VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags,
    VkDependencyFlags, uint32_t, const void*, uint32_t, const void*,
    uint32_t, const VkImageMemoryBarrier*);
typedef void (EE_VKAPI *PFN_vkCmdCopyImage)(
    VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout,
    uint32_t, const VkImageCopy*);
typedef void (EE_VKAPI *PFN_vkCmdCopyImageToBuffer)(
    VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, uint32_t,
    const VkBufferImageCopy*);
typedef VkResult (EE_VKAPI *PFN_vkMapMemory)(
    VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void**);
typedef void (EE_VKAPI *PFN_vkUnmapMemory)(VkDevice, VkDeviceMemory);

/* ---- DXVK interop -------------------------------------------------------- */
constexpr GUID kIID_ID3D9VkInteropDevice = {
    0x2eaa4b89, 0x0107, 0x4bdb, { 0x87, 0xf7, 0x0f, 0x54, 0x1c, 0x49, 0x3c, 0xe0 }
};
constexpr GUID kIID_ID3D9VkInteropTexture = {
    0xd56344f5, 0x8d35, 0x46fd, { 0x80, 0x6d, 0x94, 0xc3, 0x51, 0xb4, 0x72, 0xc1 }
};

struct ID3D9VkInteropTexture : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(
        VkImage* pHandle, VkImageLayout* pLayout,
        VkImageCreateInfo* pInfo) = 0;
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

/* ---- helpers ------------------------------------------------------------- */
enum { kLogInfo = 0, kLogWarn = 1, kLogError = 2 };
typedef void (*LogFn)(int level, const char* message);

inline const char* ResultName(VkResult result) {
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

inline uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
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

inline uint32_t FindHostMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                                   uint32_t allowed) {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((allowed & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags &
             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            return i;
        }
    }
    return UINT32_MAX;
}

inline bool ReadPipe(HANDLE pipe, void* data, DWORD size) {
    DWORD read = 0;
    return ReadFile(pipe, data, size, &read, NULL) && read == size;
}
inline bool WritePipe(HANDLE pipe, const void* data, DWORD size) {
    DWORD written = 0;
    return WriteFile(pipe, data, size, &written, NULL) && written == size;
}

/* ---- the client ---------------------------------------------------------- */
struct Client {
    /* configuration */
    ID3D9VkInteropDevice* interop;
    LogFn log;
    uint32_t width;
    uint32_t height;
    uint32_t motionWidth;
    uint32_t motionHeight;
    VkFormat motionFormat;
    bool motionUsable;
    bool ready;

    /* helper process / pipe */
    PROCESS_INFORMATION process;
    HANDLE pipe;

    /* Vulkan */
    HMODULE vulkan;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t queueFamily;
    VkPhysicalDeviceMemoryProperties memory;

    PFN_vkGetInstanceProcAddr getInstanceProc;
    PFN_vkGetDeviceProcAddr getDeviceProc;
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
    PFN_vkResetCommandBuffer resetCommandBuffer;
    PFN_vkCreateCommandPool createCommandPool;
    PFN_vkDestroyCommandPool destroyCommandPool;
    PFN_vkAllocateCommandBuffers allocateCommandBuffers;
    PFN_vkBeginCommandBuffer beginCommandBuffer;
    PFN_vkEndCommandBuffer endCommandBuffer;
    PFN_vkQueueSubmit queueSubmit;
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier;
    PFN_vkCmdCopyImage cmdCopyImage;
    PFN_vkCmdCopyImageToBuffer cmdCopyImageToBuffer;
    PFN_vkMapMemory mapMemory;
    PFN_vkUnmapMemory unmapMemory;

    VkImage inputImage;
    VkDeviceMemory inputMemory;
    VkImage outputImage;
    VkDeviceMemory outputMemory;
    VkImage depthImage;
    VkDeviceMemory depthMemory;
    VkImage motionImage;
    VkDeviceMemory motionMemory;
    VkImage motionSourceImage;
    VkDeviceMemory motionSourceMemory;
    VkImage depthSourceImage;
    VkDeviceMemory depthSourceMemory;
    VkSemaphore semaphore;
    VkCommandPool pool;
    VkCommandBuffer commandBuffer;
    VkCommandBuffer commandBufferHome;
    VkCommandBuffer activeCommandBuffer;
    VkFence fence;
    VkFence fenceHome;
    VkBuffer readbackBuffer;
    VkDeviceMemory readbackMemory;
    VkBuffer outputReadbackBuffer;
    VkDeviceMemory outputReadbackMemory;
    VkBuffer depthReadbackBuffer = 0;
    VkDeviceMemory depthReadbackMemory = 0;

    uint32_t sampleWidth;
    uint32_t sampleHeight;
    uint32_t sampleX;
    uint32_t sampleY;
    bool inputFirstUse;
    bool outputFirstUse;
    bool motionSourceFirstUse;
    bool depthSourceFirstUse;
    uint64_t frame;

    /* ---- logging ---- */
    void Say(int level, const char* format, ...) {
        if (!log) {
            return;
        }
        char buffer[1024];
        va_list args;
        va_start(args, format);
        _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
        va_end(args);
        log(level, buffer);
    }

    /* ---- buffers ---- */
    bool CreateHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                          VkBuffer* outBuffer, VkDeviceMemory* outMemory) {
        VkBufferCreateInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buffer = 0;
        VkResult result = createBuffer(device, &info, NULL, &buffer);
        if (result != VK_SUCCESS) {
            return false;
        }
        VkMemoryRequirements requirements = {};
        getBufferRequirements(device, buffer, &requirements);
        const uint32_t type = FindHostMemoryType(memory,
                                                 requirements.memoryTypeBits);
        if (type == UINT32_MAX) {
            destroyBuffer(device, buffer, NULL);
            return false;
        }
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = type;
        VkDeviceMemory imported = 0;
        result = allocateMemory(device, &allocation, NULL, &imported);
        if (result != VK_SUCCESS) {
            destroyBuffer(device, buffer, NULL);
            return false;
        }
        result = bindBufferMemory(device, buffer, imported, 0);
        if (result != VK_SUCCESS) {
            freeMemory(device, imported, NULL);
            destroyBuffer(device, buffer, NULL);
            return false;
        }
        *outBuffer = buffer;
        *outMemory = imported;
        return true;
    }

    bool ImportImage(uint32_t w, uint32_t h, uint64_t sharedHandle,
                     VkFormat format, VkImageUsageFlags usage,
                     VkDeviceSize externalAllocationSize,
                     VkImage* outImage, VkDeviceMemory* outMemory) {
        VkExternalMemoryImageCreateInfo external = {};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;

        VkImageCreateInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        info.pNext = &external;
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format;
        info.extent.width = w;
        info.extent.height = h;
        info.extent.depth = 1;
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VkImage image = 0;
        VkResult result = createImage(device, &info, NULL, &image);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: create image -> %s", ResultName(result));
            return false;
        }
        VkMemoryRequirements requirements = {};
        getImageRequirements(device, image, &requirements);
        const uint32_t type = FindMemoryType(memory, requirements.memoryTypeBits);
        if (type == UINT32_MAX) {
            destroyImage(device, image, NULL);
            return false;
        }
        VkMemoryDedicatedAllocateInfo dedicated = {};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = image;
        VkImportMemoryWin32HandleInfoKHR import = {};
        import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
        import.pNext = &dedicated;
        import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
        import.handle = (HANDLE)(uintptr_t)sharedHandle;
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.pNext = &import;
        /* A dedicated import must describe the external allocation, not what
           Vulkan would have chosen. The two can disagree for the same image. */
        const VkDeviceSize importSize =
            externalAllocationSize != 0 ? externalAllocationSize
                                        : requirements.size;
        if (externalAllocationSize != 0 &&
            externalAllocationSize != requirements.size) {
            Say(kLogInfo, "upscaler: import %ux%u fmt %u size: vk %llu, d3d12 %llu "
                "(using d3d12)", w, h, (unsigned)format,
                (unsigned long long)requirements.size,
                (unsigned long long)externalAllocationSize);
        }
        allocation.allocationSize = importSize;
        allocation.memoryTypeIndex = type;
        VkDeviceMemory imported = 0;
        result = allocateMemory(device, &allocation, NULL, &imported);
        if (result != VK_SUCCESS) {
            destroyImage(device, image, NULL);
            return false;
        }
        result = bindImageMemory(device, image, imported, 0);
        if (result != VK_SUCCESS) {
            freeMemory(device, imported, NULL);
            destroyImage(device, image, NULL);
            return false;
        }
        *outImage = image;
        *outMemory = imported;
        return true;
    }

    bool WaitTimeline(uint64_t value, uint64_t timeout, const char* label) {
        VkSemaphoreWaitInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        info.semaphoreCount = 1;
        info.pSemaphores = &semaphore;
        info.pValues = &value;
        const VkResult result = waitSemaphores(device, &info, timeout);
        Say(result == VK_SUCCESS ? kLogInfo : kLogError,
            "upscaler: %s (%llu) -> %s", label,
            (unsigned long long)value, ResultName(result));
        return result == VK_SUCCESS;
    }

    bool SignalTimeline(uint64_t value, const char* label) {
        VkSemaphoreSignalInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        info.semaphore = semaphore;
        info.value = value;
        const VkResult result = signalSemaphore(device, &info);
        Say(result == VK_SUCCESS ? kLogInfo : kLogError,
            "upscaler: %s (%llu) -> %s", label,
            (unsigned long long)value, ResultName(result));
        return result == VK_SUCCESS;
    }

    bool WaitTimelineQuiet(uint64_t value, uint64_t timeout) {
        VkSemaphoreWaitInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        info.semaphoreCount = 1;
        info.pSemaphores = &semaphore;
        info.pValues = &value;
        const VkResult result = waitSemaphores(device, &info, timeout);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: frame wait %llu -> %s",
                (unsigned long long)value, ResultName(result));
            return false;
        }
        return true;
    }

    bool SignalTimelineQuiet(uint64_t value) {
        VkSemaphoreSignalInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        info.semaphore = semaphore;
        info.value = value;
        const VkResult result = signalSemaphore(device, &info);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: frame signal %llu -> %s",
                (unsigned long long)value, ResultName(result));
            return false;
        }
        return true;
    }

    void Barrier(VkImage image, VkImageLayout from, VkImageLayout to,
                 VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
                 VkPipelineStageFlags dstStage, VkAccessFlags dstAccess,
                 uint32_t srcQueue, uint32_t dstQueue) {
        VkImageMemoryBarrier barrier = {};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;
        barrier.oldLayout = from;
        barrier.newLayout = to;
        barrier.srcQueueFamilyIndex = srcQueue;
        barrier.dstQueueFamilyIndex = dstQueue;
        barrier.image = image;
        barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.layerCount = 1;
        cmdPipelineBarrier(activeCommandBuffer, srcStage, dstStage, 0,
                           0, NULL, 0, NULL, 1, &barrier);
    }

    void BarrierGameIn(VkImage image, VkImageLayout from, VkImageLayout to) {
        Barrier(image, from, to,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    }

    void BarrierGameOut(VkImage image, VkImageLayout from, VkImageLayout to) {
        Barrier(image, from, to,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    }

    void BarrierShared(VkImage image, bool release) {
        Barrier(image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                release ? (VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT) : 0,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                release ? 0 : (VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT),
                release ? queueFamily : VK_QUEUE_FAMILY_EXTERNAL,
                release ? VK_QUEUE_FAMILY_EXTERNAL : queueFamily);
    }

    /* Depth/stencil twins of the barriers above: a D24S8 image is not a colour
       aspect. */
    void BarrierDepth(VkImage image, VkImageLayout from, VkImageLayout to,
                      VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
                      VkPipelineStageFlags dstStage, VkAccessFlags dstAccess,
                      uint32_t srcQueue, uint32_t dstQueue) {
        VkImageMemoryBarrier barrier = {};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;
        barrier.oldLayout = from;
        barrier.newLayout = to;
        barrier.srcQueueFamilyIndex = srcQueue;
        barrier.dstQueueFamilyIndex = dstQueue;
        barrier.image = image;
        barrier.subresourceRange.aspectMask =
            VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.layerCount = 1;
        cmdPipelineBarrier(activeCommandBuffer, srcStage, dstStage, 0,
                           0, NULL, 0, NULL, 1, &barrier);
    }

    void BarrierGameInDepth(VkImage image, VkImageLayout from,
                            VkImageLayout to) {
        BarrierDepth(image, from, to,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                     VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    }

    void BarrierGameOutDepth(VkImage image, VkImageLayout from,
                             VkImageLayout to) {
        BarrierDepth(image, from, to,
                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                     VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    }

    void BarrierSharedDepth(VkImage image, bool release) {
        BarrierDepth(image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                     release ? (VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT) : 0,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                     release ? 0 : (VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT),
                     release ? queueFamily : VK_QUEUE_FAMILY_EXTERNAL,
                     release ? VK_QUEUE_FAMILY_EXTERNAL : queueFamily);
    }

    bool SubmitAndWait(VkCommandBuffer cb, VkFence f, const char* label) {
        VkSubmitInfo submit = {};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cb;
        interop->LockSubmissionQueue();
        const VkResult result = queueSubmit(queue, 1, &submit, f);
        interop->ReleaseSubmissionQueue();
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s submit -> %s", label, ResultName(result));
            return false;
        }
        const VkResult waited = waitForFences(device, 1, &f, 1,
                                              10000000000ull);
        if (waited != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s fence -> %s", label,
                ResultName(waited));
            return false;
        }
        resetFences(device, 1, &f);
        return true;
    }

    /* Queue-only handshake: signal (and optionally wait on) the shared
       timeline semaphore without blocking the game thread. The GPU keeps
       running while the CPU records the next frame. */
    bool SubmitTimeline(VkCommandBuffer cb, VkFence f, bool hasWait,
                        uint64_t waitValue, uint64_t signalValue,
                        const char* label) {
        uint64_t wait = waitValue;
        uint64_t signal = signalValue;
        VkTimelineSemaphoreSubmitInfo timeline = {};
        timeline.sType =
            VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        timeline.waitSemaphoreValueCount = hasWait ? 1u : 0u;
        timeline.pWaitSemaphoreValues = hasWait ? &wait : NULL;
        timeline.signalSemaphoreValueCount = 1u;
        timeline.pSignalSemaphoreValues = &signal;

        VkPipelineStageFlags waitStage =
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo submit = {};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.pNext = &timeline;
        submit.waitSemaphoreCount = hasWait ? 1u : 0u;
        submit.pWaitSemaphores = hasWait ? &semaphore : NULL;
        submit.pWaitDstStageMask = hasWait ? &waitStage : NULL;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cb;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &semaphore;

        interop->LockSubmissionQueue();
        const VkResult result = queueSubmit(queue, 1, &submit, f);
        interop->ReleaseSubmissionQueue();
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s submit -> %s", label,
                ResultName(result));
            return false;
        }
        return true;
    }

    bool Begin(VkCommandBuffer cb, const char* label) {
        activeCommandBuffer = cb;
        resetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        const VkResult result = beginCommandBuffer(cb, &info);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s begin -> %s", label,
                ResultName(result));
            return false;
        }
        return true;
    }

    bool Start(const char* helperPath, uint32_t w, uint32_t h,
               uint32_t motionW, uint32_t motionH, VkFormat velocityFormat,
               ID3D9VkInteropDevice* interopDevice, LogFn logFn) {
        interop = interopDevice;
        log = logFn;
        DWORD startTick = GetTickCount();
        width = w;
        height = h;
        if (!motionW || !motionH) {
            motionW = w;
            motionH = h;
        }
        /* The native velocity buffer is A8R8G8B8; DXVK exposes it as either
           B8G8R8A8_UNORM (44) or R8G8B8A8_UNORM (37). Anything else disables
           the object half of the motion field but keeps the camera half. */
        const bool motionFormatOk =
            velocityFormat == 44u || velocityFormat == 37u;
        if (!motionFormatOk) {
            velocityFormat = 44u;
        }
        motionWidth = motionW;
        motionHeight = motionH;
        motionFormat = velocityFormat;
        motionUsable = motionFormatOk;
        ready = false;
        pipe = INVALID_HANDLE_VALUE;

        if (!interop || !helperPath || !w || !h) {
            return false;
        }

        interop->GetVulkanHandles(&instance, &physical, &device);
        void* queueRaw = NULL;
        uint32_t queueIndex = 0;
        interop->GetSubmissionQueue(&queueRaw, &queueIndex, &queueFamily);
        queue = (VkQueue)queueRaw;
        if (!instance || !physical || !device || !queue) {
            Say(kLogError, "upscaler: no Vulkan handles/queue");
            return false;
        }

        /* Reap a helper left behind by a previous game process. A crashed or
           killed game leaves the helper owning the named pipe, so the next
           launch hits ERROR_PIPE_BUSY and every frame fails. Match the full
           executable path so an unrelated helper.exe is never touched. */
        {
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if (snap != INVALID_HANDLE_VALUE) {
                PROCESSENTRY32 pe = {};
                pe.dwSize = sizeof(pe);
                if (Process32First(snap, &pe)) {
                    do {
                        if (_stricmp(pe.szExeFile, "helper.exe") != 0) {
                            continue;
                        }
                        HANDLE proc = OpenProcess(
                            PROCESS_QUERY_LIMITED_INFORMATION |
                                PROCESS_TERMINATE,
                            FALSE, pe.th32ProcessID);
                        if (!proc) {
                            continue;
                        }
                        char stalePath[MAX_PATH] = {0};
                        DWORD staleSize = (DWORD)sizeof(stalePath);
                        if (QueryFullProcessImageNameA(proc, 0, stalePath,
                                                       &staleSize) &&
                            _stricmp(stalePath, helperPath) == 0) {
                            Say(kLogInfo,
                                "upscaler: reaping stale helper pid %lu",
                                (unsigned long)pe.th32ProcessID);
                            TerminateProcess(proc, 0);
                            WaitForSingleObject(proc, 1000);
                        }
                        CloseHandle(proc);
                    } while (Process32Next(snap, &pe));
                }
                CloseHandle(snap);
            }
        }

        /* launch the helper */
        char helperDir[MAX_PATH] = {0};
        strncpy_s(helperDir, sizeof(helperDir), helperPath, _TRUNCATE);
        char* slash = strrchr(helperDir, '\\');
        if (slash) {
            *slash = '\0';
        }
        STARTUPINFOA startup = {};
        startup.cb = sizeof(startup);
        if (!CreateProcessA(helperPath, NULL, NULL, NULL, FALSE,
                            CREATE_NO_WINDOW, NULL, helperDir, &startup,
                            &process)) {
            Say(kLogError, "upscaler: CreateProcess failed %lu",
                (unsigned long)GetLastError());
            return false;
        }
        CloseHandle(process.hThread);
        process.hThread = NULL;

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
            Say(kLogError, "upscaler: pipe connect failed %lu",
                (unsigned long)GetLastError());
            return false;
        }
        DWORD mode = PIPE_READMODE_MESSAGE;
        SetNamedPipeHandleState(pipe, &mode, NULL, NULL);
        Say(kLogInfo, "upscaler: helper connected in %lu ms",
            (unsigned long)(GetTickCount() - startTick));

        EEUpscalerHello hello = {};
        hello.magic = EE_UPSCALER_MAGIC;
        hello.version = EE_UPSCALER_VERSION;
        hello.width = w;
        hello.height = h;
        hello.format = EE_UPSCALER_FORMAT_RGBA16F;
        hello.gamePid = GetCurrentProcessId();
        hello.motionWidth = motionW;
        hello.motionHeight = motionH;
        hello.motionFormat = motionFormat;
        if (!WritePipe(pipe, &hello, sizeof(hello))) {
            Say(kLogError, "upscaler: hello write failed");
            return false;
        }
        EEUpscalerShared shared = {};
        if (!ReadPipe(pipe, &shared, sizeof(shared)) ||
            shared.magic != EE_UPSCALER_MAGIC ||
            shared.version != EE_UPSCALER_VERSION ||
            !shared.inputTextureHandle || !shared.outputTextureHandle ||
            !shared.depthTextureHandle || !shared.motionTextureHandle ||
            !shared.motionSourceTextureHandle || !shared.fenceHandle) {
            Say(kLogError, "upscaler: shared read failed");
            return false;
        }
        Say(kLogInfo, "upscaler: helper shared %ux%u (scene %ux%u, motion %ux%u fmt %u) in %lu ms",
            shared.width, shared.height, w, h, motionW, motionH,
            (unsigned)motionFormat,
            (unsigned long)(GetTickCount() - startTick));

        /* load Vulkan and resolve */
        vulkan = LoadLibraryA("vulkan-1.dll");
        getInstanceProc = vulkan
            ? (PFN_vkGetInstanceProcAddr)GetProcAddress(vulkan,
                                                        "vkGetInstanceProcAddr")
            : NULL;
        if (!getInstanceProc) {
            Say(kLogError, "upscaler: vkGetInstanceProcAddr missing");
            return false;
        }
        getDeviceProc = (PFN_vkGetDeviceProcAddr)getInstanceProc(
            instance, "vkGetDeviceProcAddr");
        if (!getDeviceProc) {
            Say(kLogError, "upscaler: vkGetDeviceProcAddr missing");
            return false;
        }

        PFN_vkGetPhysicalDeviceMemoryProperties getMemory =
            (PFN_vkGetPhysicalDeviceMemoryProperties)
                getInstanceProc(instance, "vkGetPhysicalDeviceMemoryProperties");
        createImage = (PFN_vkCreateImage)getDeviceProc(device, "vkCreateImage");
        destroyImage = (PFN_vkDestroyImage)getDeviceProc(device, "vkDestroyImage");
        getImageRequirements = (PFN_vkGetImageMemoryRequirements)
            getDeviceProc(device, "vkGetImageMemoryRequirements");
        allocateMemory = (PFN_vkAllocateMemory)
            getDeviceProc(device, "vkAllocateMemory");
        freeMemory = (PFN_vkFreeMemory)getDeviceProc(device, "vkFreeMemory");
        bindImageMemory = (PFN_vkBindImageMemory)
            getDeviceProc(device, "vkBindImageMemory");
        createSemaphore = (PFN_vkCreateSemaphore)
            getDeviceProc(device, "vkCreateSemaphore");
        destroySemaphore = (PFN_vkDestroySemaphore)
            getDeviceProc(device, "vkDestroySemaphore");
        importSemaphore = (PFN_vkImportSemaphoreWin32HandleKHR)
            getDeviceProc(device, "vkImportSemaphoreWin32HandleKHR");
        waitSemaphores = (PFN_vkWaitSemaphores)
            getDeviceProc(device, "vkWaitSemaphores");
        signalSemaphore = (PFN_vkSignalSemaphore)
            getDeviceProc(device, "vkSignalSemaphore");
        createBuffer = (PFN_vkCreateBuffer)getDeviceProc(device, "vkCreateBuffer");
        destroyBuffer = (PFN_vkDestroyBuffer)
            getDeviceProc(device, "vkDestroyBuffer");
        getBufferRequirements = (PFN_vkGetBufferMemoryRequirements)
            getDeviceProc(device, "vkGetBufferMemoryRequirements");
        bindBufferMemory = (PFN_vkBindBufferMemory)
            getDeviceProc(device, "vkBindBufferMemory");
        createFence = (PFN_vkCreateFence)getDeviceProc(device, "vkCreateFence");
        destroyFence = (PFN_vkDestroyFence)getDeviceProc(device, "vkDestroyFence");
        waitForFences = (PFN_vkWaitForFences)
            getDeviceProc(device, "vkWaitForFences");
        resetFences = (PFN_vkResetFences)getDeviceProc(device, "vkResetFences");
        resetCommandBuffer = (PFN_vkResetCommandBuffer)
            getDeviceProc(device, "vkResetCommandBuffer");
        createCommandPool = (PFN_vkCreateCommandPool)
            getDeviceProc(device, "vkCreateCommandPool");
        destroyCommandPool = (PFN_vkDestroyCommandPool)
            getDeviceProc(device, "vkDestroyCommandPool");
        allocateCommandBuffers = (PFN_vkAllocateCommandBuffers)
            getDeviceProc(device, "vkAllocateCommandBuffers");
        beginCommandBuffer = (PFN_vkBeginCommandBuffer)
            getDeviceProc(device, "vkBeginCommandBuffer");
        endCommandBuffer = (PFN_vkEndCommandBuffer)
            getDeviceProc(device, "vkEndCommandBuffer");
        queueSubmit = (PFN_vkQueueSubmit)getDeviceProc(device, "vkQueueSubmit");
        cmdPipelineBarrier = (PFN_vkCmdPipelineBarrier)
            getDeviceProc(device, "vkCmdPipelineBarrier");
        cmdCopyImage = (PFN_vkCmdCopyImage)
            getDeviceProc(device, "vkCmdCopyImage");
        cmdCopyImageToBuffer = (PFN_vkCmdCopyImageToBuffer)
            getDeviceProc(device, "vkCmdCopyImageToBuffer");
        mapMemory = (PFN_vkMapMemory)getDeviceProc(device, "vkMapMemory");
        unmapMemory = (PFN_vkUnmapMemory)getDeviceProc(device, "vkUnmapMemory");

        if (!getMemory || !createImage || !destroyImage || !getImageRequirements ||
            !allocateMemory || !freeMemory || !bindImageMemory ||
            !createSemaphore || !destroySemaphore || !importSemaphore ||
            !waitSemaphores || !signalSemaphore || !createBuffer ||
            !destroyBuffer || !getBufferRequirements || !bindBufferMemory ||
            !createFence || !destroyFence || !waitForFences || !resetFences ||
            !resetCommandBuffer || !createCommandPool || !destroyCommandPool ||
            !allocateCommandBuffers || !beginCommandBuffer || !endCommandBuffer ||
            !queueSubmit || !cmdPipelineBarrier || !cmdCopyImage ||
            !cmdCopyImageToBuffer || !mapMemory || !unmapMemory) {
            Say(kLogError, "upscaler: required Vulkan entry points missing");
            return false;
        }

        getMemory(physical, &memory);

        /* The depth and motion images are written by the helper's D3D12 aux
           pass and consumed by DLSS there. The game side never touches them,
           so they are deliberately not imported: their Vulkan requirement can
           exceed the D3D12 allocation, and an unused undersized import is pure
           risk. Only the transport images cross the process boundary. */
        if (!ImportImage(w, h, shared.inputTextureHandle,
                         VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         (VkDeviceSize)shared.inputAllocationSize,
                         &inputImage, &inputMemory)) {
            Say(kLogError, "upscaler: import input image failed");
            return false;
        }
        if (!ImportImage(w, h, shared.outputTextureHandle,
                         VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         (VkDeviceSize)shared.outputAllocationSize,
                         &outputImage, &outputMemory)) {
            Say(kLogError, "upscaler: import output image failed");
            return false;
        }
        if (!ImportImage(motionW, motionH, shared.motionSourceTextureHandle,
                         motionFormat,
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         (VkDeviceSize)shared.motionSourceAllocationSize,
                         &motionSourceImage, &motionSourceMemory)) {
            Say(kLogError, "upscaler: import motion source failed");
            return false;
        }
        if (!ImportImage(w, h, shared.depthSourceTextureHandle,
                         VK_FORMAT_D24_UNORM_S8_UINT,
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         (VkDeviceSize)shared.depthSourceAllocationSize,
                         &depthSourceImage, &depthSourceMemory)) {
            Say(kLogError, "upscaler: import depth source failed");
            return false;
        }

        VkSemaphoreTypeCreateInfo typeInfo = {};
        typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo semaphoreInfo = {};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        semaphoreInfo.pNext = &typeInfo;
        VkResult result = createSemaphore(device, &semaphoreInfo, NULL,
                                          &semaphore);
        if (result == VK_SUCCESS) {
            VkImportSemaphoreWin32HandleInfoKHR import = {};
            import.sType =
                VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR;
            import.semaphore = semaphore;
            import.handleType =
                VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
            import.handle = (HANDLE)(uintptr_t)shared.fenceHandle;
            result = importSemaphore(device, &import);
        }
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: fence import -> %s", ResultName(result));
            return false;
        }

        VkCommandPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = queueFamily;
        result = createCommandPool(device, &poolInfo, NULL, &pool);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: create command pool -> %s",
                ResultName(result));
            return false;
        }
        VkCommandBufferAllocateInfo allocateInfo = {};
        allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocateInfo.commandPool = pool;
        allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocateInfo.commandBufferCount = 2;
        VkCommandBuffer buffers[2] = {};
        result = allocateCommandBuffers(device, &allocateInfo, buffers);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: allocate command buffers -> %s",
                ResultName(result));
            return false;
        }
        commandBuffer = buffers[0];
        commandBufferHome = buffers[1];
        VkFenceCreateInfo fenceInfo = {};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        result = createFence(device, &fenceInfo, NULL, &fence);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: create fence -> %s", ResultName(result));
            return false;
        }
        result = createFence(device, &fenceInfo, NULL, &fenceHome);
        if (result != VK_SUCCESS) {
            Say(kLogError, "upscaler: create home fence -> %s",
                ResultName(result));
            return false;
        }

        sampleWidth = w < 512u ? w : 512u;
        sampleHeight = h < 512u ? h : 512u;
        sampleX = (w - sampleWidth) / 2u;
        sampleY = (h - sampleHeight) / 2u;
        const VkDeviceSize sampleBytes =
            (VkDeviceSize)sampleWidth * (VkDeviceSize)sampleHeight * 8ull;
        if (!CreateHostBuffer(sampleBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              &readbackBuffer, &readbackMemory)) {
            Say(kLogError, "upscaler: create readback buffer failed");
            return false;
        }
        if (!CreateHostBuffer(sampleBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              &outputReadbackBuffer, &outputReadbackMemory)) {
            Say(kLogError, "upscaler: create output readback buffer failed");
            return false;
        }
        const VkDeviceSize depthReadbackBytes =
            (VkDeviceSize)w * (VkDeviceSize)h * 4ull;
        if (!CreateHostBuffer(depthReadbackBytes,
                              VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              &depthReadbackBuffer, &depthReadbackMemory)) {
            Say(kLogError, "upscaler: create depth readback buffer failed");
            return false;
        }

        inputFirstUse = true;
        outputFirstUse = true;
        motionSourceFirstUse = true;
        depthSourceFirstUse = true;
        frame = 0;
        if (!WaitTimeline(EE_UPSCALER_VALUE_RESOURCES_READY, 10000000000ull,
                          "wait resources")) {
            return false;
        }
        ready = true;
        Say(kLogInfo, "upscaler: client ready (%.0f MiB readback) in %lu ms",
            (double)sampleBytes / (1024.0 * 1024.0),
            (unsigned long)(GetTickCount() - startTick));
        return true;
    }

    bool RoundTrip(VkImage source, VkImageLayout sourceLayout,
                   VkFormat sourceFormat, const char* label) {
        if (!ready) {
            return false;
        }
        if (sourceFormat != VK_FORMAT_R16G16B16A16_SFLOAT) {
            Say(kLogError, "upscaler: %s source format %u is not RGBA16F",
                label, (unsigned)sourceFormat);
            return false;
        }

        interop->FlushRenderingCommands();

        const VkImageLayout copyLayout =
            sourceLayout == VK_IMAGE_LAYOUT_GENERAL
                ? sourceLayout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkDeviceSize sampleBytes =
            (VkDeviceSize)sampleWidth * (VkDeviceSize)sampleHeight * 8ull;

        /* pass 1: scene -> input, sample the input, release input and output */
        if (!Begin(commandBuffer, "upload")) {
            return false;
        }
        BarrierGameIn(source, sourceLayout, copyLayout);
        if (inputFirstUse) {
            Barrier(inputImage, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_GENERAL,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                    VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
            inputFirstUse = false;
        }

        VkImageCopy copy = {};
        copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.srcSubresource.layerCount = 1;
        copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.dstSubresource.layerCount = 1;
        copy.extent.width = width;
        copy.extent.height = height;
        copy.extent.depth = 1;
        cmdCopyImage(activeCommandBuffer, source, copyLayout, inputImage,
                     VK_IMAGE_LAYOUT_GENERAL, 1, &copy);

        VkBufferImageCopy region = {};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageOffset.x = (int32_t)sampleX;
        region.imageOffset.y = (int32_t)sampleY;
        region.imageExtent.width = sampleWidth;
        region.imageExtent.height = sampleHeight;
        region.imageExtent.depth = 1;
        cmdCopyImageToBuffer(activeCommandBuffer, inputImage, VK_IMAGE_LAYOUT_GENERAL,
                             readbackBuffer, 1, &region);

        /* hand the output to the helper for the first time */
        Barrier(outputImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
        BarrierShared(inputImage, true /*release*/);
        BarrierGameOut(source, copyLayout, sourceLayout);
        if (endCommandBuffer(commandBuffer) != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s upload record failed", label);
            return false;
        }
        if (!SubmitAndWait(commandBuffer, fence, "upload")) {
            return false;
        }
        if (!SignalTimeline(EE_UPSCALER_VALUE_INPUT_READY,
                            "signal input ready")) {
            return false;
        }
        if (!WaitTimeline(EE_UPSCALER_VALUE_OUTPUT_READY, 10000000000ull,
                          "wait output ready")) {
            return false;
        }

        /* pass 2: acquire the output and sample it */
        if (!Begin(commandBuffer, "readback")) {
            return false;
        }
        BarrierShared(outputImage, false /*acquire*/);
        cmdCopyImageToBuffer(activeCommandBuffer, outputImage,
                             VK_IMAGE_LAYOUT_GENERAL, outputReadbackBuffer,
                             1, &region);
        if (endCommandBuffer(commandBuffer) != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s readback record failed", label);
            return false;
        }
        if (!SubmitAndWait(commandBuffer, fence, "readback")) {
            return false;
        }

        void* inputMapped = NULL;
        void* outputMapped = NULL;
        if (mapMemory(device, readbackMemory, 0, sampleBytes, 0, &inputMapped) !=
                VK_SUCCESS || !inputMapped) {
            Say(kLogError, "upscaler: %s input map failed", label);
            return false;
        }
        if (mapMemory(device, outputReadbackMemory, 0, sampleBytes, 0,
                      &outputMapped) != VK_SUCCESS || !outputMapped) {
            Say(kLogError, "upscaler: %s output map failed", label);
            return false;
        }
        const uint16_t* inputWords = (const uint16_t*)inputMapped;
        const uint16_t* outputWords = (const uint16_t*)outputMapped;
        const uint32_t words = sampleWidth * sampleHeight * 4u;
        uint32_t mismatches = 0;
        uint32_t firstMismatch = 0;
        for (uint32_t i = 0; i < words; ++i) {
            if (inputWords[i] != outputWords[i]) {
                if (mismatches == 0) {
                    firstMismatch = i;
                }
                ++mismatches;
            }
        }
        unmapMemory(device, outputReadbackMemory);
        unmapMemory(device, readbackMemory);

        Say(mismatches == 0 ? kLogInfo : kLogError,
            "upscaler: %s sample %ux%u compare mismatches=%u",
            label, sampleWidth, sampleHeight, mismatches);
        if (mismatches) {
            Say(kLogError, "upscaler: %s first mismatch word %u: in 0x%04X out 0x%04X",
                label, firstMismatch, inputWords[firstMismatch],
                outputWords[firstMismatch]);
        }

        if (!SignalTimeline(EE_UPSCALER_VALUE_FINISHED, "signal finished")) {
            return false;
        }
        Say(mismatches == 0 ? kLogInfo : kLogError,
            "upscaler: %s round trip %s", label,
            mismatches == 0 ? "OK" : "FAILED");
        return mismatches == 0;
    }

    /* One frame of the streaming pipeline: scene -> shared input, the native
       velocity buffer -> shared motion source, helper copy/DLAA, output ->
       scene (in place). The caller runs this at the uber post before the post
       draw, so the post reads the resolved scene. */
    bool ProcessFrame(VkImage scene, VkImageLayout sceneLayout,
                      VkFormat sceneFormat,
                      VkImage motionSource, VkImageLayout motionSourceLayout,
                      VkFormat motionSourceFormat,
                      VkImage depthSource, VkImageLayout depthSourceLayout,
                      VkFormat depthSourceFormat,
                      const float* inverseViewProjection,
                      const float* previousViewProjection,
                      int hasCamera, int hasMotion,
                      float jitterX, float jitterY,
                      int reset, float minZ, float maxZ, const char* label) {
        if (!ready) {
            return false;
        }
        if (sceneFormat != VK_FORMAT_R16G16B16A16_SFLOAT) {
            Say(kLogError, "upscaler: %s scene format %u is not RGBA16F",
                label, (unsigned)sceneFormat);
            return false;
        }
        const bool useMotion =
            hasMotion && motionSource && motionSourceFormat == motionFormat &&
            motionWidth == width && motionHeight == height;
        const bool useDepth =
            depthSource && depthSourceFormat == VK_FORMAT_D24_UNORM_S8_UINT;
        const bool trace = frame < 8ull || (frame % 60ull) == 0ull;
        if (trace) {
            Say(kLogInfo,
                "upscaler: %s frame %llu enter useMotion=%d useDepth=%d src=%llu layout=%u",
                label, (unsigned long long)frame, useMotion ? 1 : 0,
                useDepth ? 1 : 0,
                (unsigned long long)motionSource,
                (unsigned)motionSourceLayout);
        }

        interop->FlushRenderingCommands();

        const VkImageLayout srcCopy =
            sceneLayout == VK_IMAGE_LAYOUT_GENERAL
                ? sceneLayout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkImageLayout dstCopy =
            sceneLayout == VK_IMAGE_LAYOUT_GENERAL
                ? sceneLayout : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        const uint64_t inputReady = EE_UPSCALER_FRAME_INPUT_READY(frame);
        const uint64_t outputReady = EE_UPSCALER_FRAME_OUTPUT_READY(frame);
        const uint64_t finished = EE_UPSCALER_FRAME_FINISHED(frame);
        const bool verify = (frame == 0);

        if (frame > 0) {
            VkFence previous[2] = { fence, fenceHome };
            const VkResult waited = waitForFences(device, 2, previous, 1,
                                                  10000000000ull);
            if (waited != VK_SUCCESS) {
                Say(kLogError, "upscaler: %s previous frame -> %s", label,
                    ResultName(waited));
                return false;
            }
            resetFences(device, 2, previous);
        }

        /* One-shot proof that the engine depth copy landed: read a full frame
           of the shared depth after the previous frame's capture fence. */
        if (frame == 1) {
            const VkDeviceSize depthReadbackBytes =
                (VkDeviceSize)width * (VkDeviceSize)height * 4ull;
            void* depthMapped = NULL;
            if (mapMemory(device, depthReadbackMemory, 0, depthReadbackBytes,
                          0, &depthMapped) == VK_SUCCESS && depthMapped) {
                const uint32_t* pixels = (const uint32_t*)depthMapped;
                const uint32_t count = width * height;
                float minV = 1e30f, maxV = -1e30f;
                double sum = 0.0;
                for (uint32_t i = 0; i < count; ++i) {
                    const uint32_t d24 = pixels[i] & 0xFFFFFFu;
                    const float v = (float)d24 / 16777215.0f;
                    if (v < minV) minV = v;
                    if (v > maxV) maxV = v;
                    sum += v;
                }
                const uint32_t center =
                    pixels[(height / 2) * width + width / 2] & 0xFFFFFFu;
                Say(kLogInfo,
                    "upscaler: shared depth readback min %.4f max %.4f "
                    "mean %.4f center %.4f",
                    minV, maxV, (float)(sum / (double)count),
                    (float)center / 16777215.0f);
                unmapMemory(device, depthReadbackMemory);
            }
        }

        VkBufferImageCopy region = {};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageOffset.x = (int32_t)sampleX;
        region.imageOffset.y = (int32_t)sampleY;
        region.imageExtent.width = sampleWidth;
        region.imageExtent.height = sampleHeight;
        region.imageExtent.depth = 1;

        /* pass 1: scene -> input */
        if (!Begin(commandBuffer, "frame capture")) {
            return false;
        }
        if (inputFirstUse) {
            Barrier(inputImage, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_GENERAL,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                    VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
            inputFirstUse = false;
        } else {
            BarrierShared(inputImage, false /*acquire*/);
        }
        if (outputFirstUse) {
            Barrier(outputImage, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_GENERAL,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                    queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
            outputFirstUse = false;
        }
        if (useMotion) {
            if (motionSourceFirstUse) {
                Barrier(motionSourceImage, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_GENERAL,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
                motionSourceFirstUse = false;
            } else {
                BarrierShared(motionSourceImage, false /*acquire*/);
            }
        }
        if (sceneLayout != VK_IMAGE_LAYOUT_GENERAL) {
            BarrierGameIn(scene, sceneLayout, srcCopy);
        }
        VkImageCopy copy = {};
        copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.srcSubresource.layerCount = 1;
        copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.dstSubresource.layerCount = 1;
        copy.extent.width = width;
        copy.extent.height = height;
        copy.extent.depth = 1;
        cmdCopyImage(activeCommandBuffer, scene, srcCopy, inputImage,
                     VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        if (useMotion) {
            const VkImageLayout motionSrcCopy =
                motionSourceLayout == VK_IMAGE_LAYOUT_GENERAL
                    ? motionSourceLayout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            if (motionSourceLayout != VK_IMAGE_LAYOUT_GENERAL) {
                BarrierGameIn(motionSource, motionSourceLayout, motionSrcCopy);
            }
            cmdCopyImage(activeCommandBuffer, motionSource, motionSrcCopy,
                         motionSourceImage, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
            if (motionSourceLayout != VK_IMAGE_LAYOUT_GENERAL) {
                BarrierGameOut(motionSource, motionSrcCopy, motionSourceLayout);
            }
        }
        if (useDepth) {
            if (depthSourceFirstUse) {
                BarrierDepth(depthSourceImage, VK_IMAGE_LAYOUT_UNDEFINED,
                             VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_ACCESS_MEMORY_WRITE_BIT |
                                 VK_ACCESS_MEMORY_READ_BIT,
                             VK_QUEUE_FAMILY_IGNORED,
                             VK_QUEUE_FAMILY_IGNORED);
                depthSourceFirstUse = false;
            } else {
                BarrierSharedDepth(depthSourceImage, false /*acquire*/);
            }
            const VkImageLayout depthSrcCopy =
                depthSourceLayout == VK_IMAGE_LAYOUT_GENERAL
                    ? depthSourceLayout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            if (depthSourceLayout != VK_IMAGE_LAYOUT_GENERAL) {
                BarrierGameInDepth(depthSource, depthSourceLayout,
                                   depthSrcCopy);
            }
            VkImageCopy depthCopy = copy;
            depthCopy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            depthCopy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            cmdCopyImage(activeCommandBuffer, depthSource, depthSrcCopy,
                         depthSourceImage, VK_IMAGE_LAYOUT_GENERAL, 1,
                         &depthCopy);
            if (depthSourceLayout != VK_IMAGE_LAYOUT_GENERAL) {
                BarrierGameOutDepth(depthSource, depthSrcCopy,
                                    depthSourceLayout);
            }
            if (frame == 0) {
                VkBufferImageCopy depthReadbackRegion = {};
                depthReadbackRegion.imageSubresource.aspectMask =
                    VK_IMAGE_ASPECT_DEPTH_BIT;
                depthReadbackRegion.imageSubresource.layerCount = 1;
                depthReadbackRegion.imageExtent.width = width;
                depthReadbackRegion.imageExtent.height = height;
                depthReadbackRegion.imageExtent.depth = 1;
                cmdCopyImageToBuffer(activeCommandBuffer, depthSource,
                                     depthSrcCopy,
                                     depthReadbackBuffer, 1,
                                     &depthReadbackRegion);
            }
            BarrierSharedDepth(depthSourceImage, true /*release*/);
        }
        if (verify) {
            cmdCopyImageToBuffer(activeCommandBuffer, scene, srcCopy, readbackBuffer,
                                 1, &region);
        }
        if (sceneLayout != VK_IMAGE_LAYOUT_GENERAL) {
            BarrierGameOut(scene, srcCopy, sceneLayout);
        }
        BarrierShared(inputImage, true /*release*/);
        if (useMotion) {
            BarrierShared(motionSourceImage, true /*release*/);
        }
        if (endCommandBuffer(commandBuffer) != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s capture record failed", label);
            return false;
        }
        /* Write the per-frame message before the queue signal, so the helper
           cannot wake on input-ready and miss it. */
        EEUpscalerMessage message = {};
        message.magic = EE_UPSCALER_MAGIC;
        message.version = EE_UPSCALER_VERSION;
        message.type = EE_UPSCALER_MSG_FRAME;
        message.jitterX = jitterX;
        message.jitterY = jitterY;
        message.reset = reset ? 1u : 0u;
        message.minZ = minZ;
        message.maxZ = maxZ;
        message.hasCamera = hasCamera ? 1u : 0u;
        message.hasMotion = useMotion ? 1u : 0u;
        message.hasDepth = useDepth ? 1u : 0u;
        if (inverseViewProjection) {
            memcpy(message.inverseViewProjection, inverseViewProjection,
                   sizeof(message.inverseViewProjection));
        }
        if (previousViewProjection) {
            memcpy(message.previousViewProjection, previousViewProjection,
                   sizeof(message.previousViewProjection));
        }
        WritePipe(pipe, &message, sizeof(message));

        if (!SubmitTimeline(commandBuffer, fence, false, 0, inputReady,
                            "frame capture")) {
            return false;
        }
        if (trace) {
            Say(kLogInfo,
                "upscaler: %s frame %llu capture queued (input %llu)",
                label, (unsigned long long)frame,
                (unsigned long long)inputReady);
        }
        if (!WaitTimelineQuiet(outputReady, 10000000000ull)) {
            return false;
        }
        if (trace) {
            Say(kLogInfo, "upscaler: %s frame %llu output ready",
                label, (unsigned long long)frame);
        }

        /* pass 2: output -> scene (in place) */
        if (!Begin(commandBufferHome, "frame home")) {
            return false;
        }
        BarrierShared(outputImage, false /*acquire*/);
        if (sceneLayout != VK_IMAGE_LAYOUT_GENERAL) {
            BarrierGameIn(scene, sceneLayout, dstCopy);
        }
        cmdCopyImage(activeCommandBuffer, outputImage, VK_IMAGE_LAYOUT_GENERAL,
                     scene, dstCopy, 1, &copy);
        if (verify) {
            cmdCopyImageToBuffer(activeCommandBuffer, scene, dstCopy,
                                 outputReadbackBuffer, 1, &region);
        }
        if (sceneLayout != VK_IMAGE_LAYOUT_GENERAL) {
            BarrierGameOut(scene, dstCopy, sceneLayout);
        }
        BarrierShared(outputImage, true /*release*/);
        if (endCommandBuffer(commandBufferHome) != VK_SUCCESS) {
            Say(kLogError, "upscaler: %s home record failed", label);
            return false;
        }
        if (!SubmitTimeline(commandBufferHome, fenceHome, false, 0, finished,
                            "frame home")) {
            return false;
        }
        if (trace) {
            Say(kLogInfo,
                "upscaler: %s frame %llu home queued (done %llu)",
                label, (unsigned long long)frame,
                (unsigned long long)finished);
        }
        if (verify) {
            VkFence verifyFence = fenceHome;
            const VkResult verifyWait =
                waitForFences(device, 1, &verifyFence, 1, 10000000000ull);
            if (verifyWait != VK_SUCCESS) {
                Say(kLogError, "upscaler: %s verify fence -> %s", label,
                    ResultName(verifyWait));
            } else {
                const VkDeviceSize sampleBytes =
                    (VkDeviceSize)sampleWidth * (VkDeviceSize)sampleHeight * 8ull;
                void* inputMapped = NULL;
                void* outputMapped = NULL;
                const bool mapped =
                    mapMemory(device, readbackMemory, 0, sampleBytes, 0,
                              &inputMapped) == VK_SUCCESS && inputMapped &&
                    mapMemory(device, outputReadbackMemory, 0, sampleBytes, 0,
                              &outputMapped) == VK_SUCCESS && outputMapped;
                if (mapped) {
                    const uint16_t* inputWords = (const uint16_t*)inputMapped;
                    const uint16_t* outputWords = (const uint16_t*)outputMapped;
                    const uint32_t words = sampleWidth * sampleHeight * 4u;
                    uint32_t nonzero = 0;
                    uint32_t different = 0;
                    for (uint32_t i = 0; i < words; ++i) {
                        if (outputWords[i]) {
                            ++nonzero;
                        }
                        if (outputWords[i] != inputWords[i]) {
                            ++different;
                        }
                    }
                    Say(nonzero == 0 ? kLogError : kLogInfo,
                        "upscaler: %s output verify nonzero=%u/%u diff=%u",
                        label, nonzero, words, different);
                    unmapMemory(device, outputReadbackMemory);
                    unmapMemory(device, readbackMemory);
                } else {
                    Say(kLogError, "upscaler: %s output verify map failed", label);
                }
            }
        }

        ++frame;
        if (frame == 1 || (frame % 300) == 0) {
            Say(kLogInfo, "upscaler: %s frame %llu complete", label,
                (unsigned long long)frame);
        }
        return true;
    }

    void Stop() {
        if (pipe != INVALID_HANDLE_VALUE) {
            EEUpscalerMessage done = {};
            done.magic = EE_UPSCALER_MAGIC;
            done.version = EE_UPSCALER_VERSION;
            done.type = EE_UPSCALER_MSG_DONE;
            WritePipe(pipe, &done, sizeof(done));
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        if (process.hProcess) {
            WaitForSingleObject(process.hProcess, 5000);
            CloseHandle(process.hProcess);
            process.hProcess = NULL;
        }
        if (device) {
            if (semaphore) destroySemaphore(device, semaphore, NULL);
            if (readbackBuffer) destroyBuffer(device, readbackBuffer, NULL);
            if (readbackMemory) freeMemory(device, readbackMemory, NULL);
            if (outputReadbackBuffer) destroyBuffer(device, outputReadbackBuffer, NULL);
            if (outputReadbackMemory) freeMemory(device, outputReadbackMemory, NULL);
            if (depthReadbackBuffer) destroyBuffer(device, depthReadbackBuffer, NULL);
            if (depthReadbackMemory) freeMemory(device, depthReadbackMemory, NULL);
            if (outputImage) destroyImage(device, outputImage, NULL);
            if (outputMemory) freeMemory(device, outputMemory, NULL);
            if (depthImage) destroyImage(device, depthImage, NULL);
            if (depthMemory) freeMemory(device, depthMemory, NULL);
            if (motionImage) destroyImage(device, motionImage, NULL);
            if (motionMemory) freeMemory(device, motionMemory, NULL);
            if (motionSourceImage) destroyImage(device, motionSourceImage, NULL);
            if (motionSourceMemory) freeMemory(device, motionSourceMemory, NULL);
            if (depthSourceImage) destroyImage(device, depthSourceImage, NULL);
            if (depthSourceMemory) freeMemory(device, depthSourceMemory, NULL);
            if (inputImage) destroyImage(device, inputImage, NULL);
            if (inputMemory) freeMemory(device, inputMemory, NULL);
            if (fence) destroyFence(device, fence, NULL);
            if (fenceHome) destroyFence(device, fenceHome, NULL);
            if (pool) destroyCommandPool(device, pool, NULL);
        }
        semaphore = 0; readbackBuffer = 0; readbackMemory = 0;
        outputReadbackBuffer = 0; outputReadbackMemory = 0;
        depthReadbackBuffer = 0; depthReadbackMemory = 0;
        outputImage = 0; outputMemory = 0;
        depthImage = 0; depthMemory = 0;
        motionImage = 0; motionMemory = 0;
        motionSourceImage = 0; motionSourceMemory = 0;
        depthSourceImage = 0; depthSourceMemory = 0;
        inputImage = 0; inputMemory = 0;
        fence = 0; fenceHome = 0; pool = 0;
        commandBuffer = 0; commandBufferHome = 0; activeCommandBuffer = 0;
        ready = false;
    }
};

} // namespace ee_upscaler

#endif /* EE_UPSCALER_CLIENT_H */
