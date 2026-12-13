/* ---------------------------------------------------------------------------
   Enslaved Enhanced - DXVK D3D9 interop (Vulkan ABI subset)
   ---------------------------------------------------------------------------
   The 32-bit view of DXVK's `ID3D9VkInteropDevice` / `ID3D9VkInteropTexture`
   interfaces and the handful of Vulkan types and constants the MSAA resolve
   needs to reach the underlying VkImage.

   ABI note: `VkCommandBuffer` is a dispatchable (pointer-sized) handle; the
   rest of the non-dispatchable handles are 8-byte values on 32-bit. Typing
   `VkCommandBuffer` as uint64_t shifts the next argument and crashes
   nvoglv32.dll. Keep it `uintptr_t`.

   Header-only: every function is inline.
   --------------------------------------------------------------------------- */
#ifndef EE_DXVK_INTEROP_H
#define EE_DXVK_INTEROP_H

#include <windows.h>
#include <d3d9.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
namespace dxvk_interop {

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


} // namespace dxvk_interop

#endif /* EE_DXVK_INTEROP_H */
