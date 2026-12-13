#pragma once
/* In-process MSAA resolve for the offscreen world target.

   The engine renders the world into a multisampled HDR target whose alpha
   carries the device depth. D3D9's own resolve averages that alpha, which
   corrupts the depth the engine's fog/AO/distortion/motion-blur/shadow shaders
   read. This module resolves the target on DXVK's own Vulkan queue: RGB is
   averaged like the hardware would, alpha is taken from the sample that won the
   depth test, and the result is written straight into the engine's
   single-sample scene texture as a colour attachment.

   The twins are created through ID3D9VkInteropDevice::CreateImage with
   IsAttachmentOnly=false so their VkImages carry VK_IMAGE_USAGE_SAMPLED_BIT.
   Everything stays on DXVK's device and queue; the interop's
   FlushRenderingCommands/LockSubmissionQueue pair orders our pass between the
   world pass and the engine's post chain. */

#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "core/upscaler_client.h"

namespace ee_msaa {

using namespace ee_upscaler;

/* ---- extra Vulkan ABI ---------------------------------------------------- */
typedef uint64_t VkImageView;
typedef uint64_t VkShaderModule;
typedef uint64_t VkPipelineLayout;
typedef uint64_t VkPipeline;
typedef uint64_t VkDescriptorSetLayout;
typedef uint64_t VkDescriptorPool;
typedef uint64_t VkDescriptorSet;
typedef uint64_t VkRenderPass;
typedef uint64_t VkFramebuffer;
typedef uint64_t VkPipelineCache;
typedef uint32_t VkShaderStageFlags;
typedef uint32_t VkDescriptorType;
typedef uint32_t VkImageViewType;
typedef uint32_t VkComponentSwizzle;
typedef uint32_t VkAttachmentLoadOp;
typedef uint32_t VkAttachmentStoreOp;
typedef uint32_t VkPipelineBindPoint;
typedef uint32_t VkDynamicState;
typedef uint32_t VkPrimitiveTopology;
typedef uint32_t VkPolygonMode;
typedef uint32_t VkCullModeFlags;
typedef uint32_t VkFrontFace;
typedef uint32_t VkColorComponentFlags;
typedef uint32_t VkSubpassContents;
typedef uint32_t VkPipelineCreateFlags;
typedef uint32_t VkCompareOp;
typedef uint32_t VkStencilOp;
typedef uint32_t VkPipelineDepthStencilStateCreateFlags;

constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO = 15u;
constexpr VkStructureType VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO = 16u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO = 18u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO = 19u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO = 20u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO = 21u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO = 22u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO = 23u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO = 26u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO = 27u;
constexpr VkStructureType VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO = 28u;
constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO = 30u;
constexpr VkStructureType VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO = 32u;
constexpr VkStructureType VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO = 33u;
constexpr VkStructureType VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO = 34u;
constexpr VkStructureType VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET = 35u;
constexpr VkStructureType VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO = 37u;
constexpr VkStructureType VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO = 38u;
constexpr VkStructureType VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO = 43u;

constexpr VkSampleCountFlagBits VK_SAMPLE_COUNT_4_BIT = 4u;
constexpr VkImageLayout VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5u;
constexpr VkImageViewType VK_IMAGE_VIEW_TYPE_2D = 1u;
constexpr VkComponentSwizzle VK_COMPONENT_SWIZZLE_IDENTITY = 0u;
constexpr VkAttachmentLoadOp VK_ATTACHMENT_LOAD_OP_DONT_CARE = 2u;
constexpr VkAttachmentStoreOp VK_ATTACHMENT_STORE_OP_STORE = 0u;
constexpr VkAttachmentStoreOp VK_ATTACHMENT_STORE_OP_DONT_CARE = 1u;
constexpr VkPipelineBindPoint VK_PIPELINE_BIND_POINT_GRAPHICS = 0u;
constexpr VkSubpassContents VK_SUBPASS_CONTENTS_INLINE = 0u;
constexpr VkDynamicState VK_DYNAMIC_STATE_VIEWPORT = 0u;
constexpr VkDynamicState VK_DYNAMIC_STATE_SCISSOR = 1u;
constexpr VkPrimitiveTopology VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST = 3u;
constexpr VkPolygonMode VK_POLYGON_MODE_FILL = 0u;
constexpr VkCullModeFlags VK_CULL_MODE_NONE = 0u;
constexpr VkFrontFace VK_FRONT_FACE_COUNTER_CLOCKWISE = 0u;
constexpr VkDescriptorType VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE = 2u;
constexpr VkShaderStageFlags VK_SHADER_STAGE_VERTEX_BIT = 0x1u;
constexpr VkShaderStageFlags VK_SHADER_STAGE_FRAGMENT_BIT = 0x10u;
constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT = 0x80u;
constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT = 0x400u;
constexpr VkAccessFlags VK_ACCESS_SHADER_READ_BIT = 0x20u;
constexpr VkAccessFlags VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT = 0x400u;
constexpr VkColorComponentFlags VK_COLOR_COMPONENT_R_BIT = 0x1u;
constexpr VkColorComponentFlags VK_COLOR_COMPONENT_G_BIT = 0x2u;
constexpr VkColorComponentFlags VK_COLOR_COMPONENT_B_BIT = 0x4u;
constexpr VkColorComponentFlags VK_COLOR_COMPONENT_A_BIT = 0x8u;
constexpr VkFormat VK_FORMAT_R16G16B16A16_SFLOAT_LOCAL = 97u;

/* Depth resolve additions. */
constexpr VkFormat VK_FORMAT_D24_UNORM_S8_UINT_LOCAL = 129u;
constexpr VkImageLayout VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL = 3u;
constexpr VkImageLayout VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4u;
constexpr VkImageUsageFlags VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT =
    0x20u;
constexpr VkStructureType
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO = 24u;
constexpr VkCompareOp VK_COMPARE_OP_ALWAYS = 7u;

typedef struct VkComponentMapping {
    VkComponentSwizzle r, g, b, a;
} VkComponentMapping;

typedef struct VkExtent2D {
    uint32_t width, height;
} VkExtent2D;

typedef struct VkOffset2D {
    int32_t x, y;
} VkOffset2D;

typedef struct VkRect2D {
    VkOffset2D offset;
    VkExtent2D extent;
} VkRect2D;

typedef struct VkViewport {
    float x, y, width, height, minDepth, maxDepth;
} VkViewport;

typedef struct VkImageViewCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    VkImage image;
    VkImageViewType viewType;
    VkFormat format;
    VkComponentMapping components;
    VkImageSubresourceRange subresourceRange;
} VkImageViewCreateInfo;

typedef struct VkShaderModuleCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    size_t codeSize;
    const uint32_t* pCode;
} VkShaderModuleCreateInfo;

typedef struct VkDescriptorSetLayoutBinding {
    uint32_t binding;
    VkDescriptorType descriptorType;
    uint32_t descriptorCount;
    VkShaderStageFlags stageFlags;
    const void* pImmutableSamplers;
} VkDescriptorSetLayoutBinding;

typedef struct VkDescriptorSetLayoutCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t bindingCount;
    const VkDescriptorSetLayoutBinding* pBindings;
} VkDescriptorSetLayoutCreateInfo;

typedef struct VkPushConstantRange {
    VkShaderStageFlags stageFlags;
    uint32_t offset;
    uint32_t size;
} VkPushConstantRange;

typedef struct VkPipelineLayoutCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t setLayoutCount;
    const VkDescriptorSetLayout* pSetLayouts;
    uint32_t pushConstantRangeCount;
    const VkPushConstantRange* pPushConstantRanges;
} VkPipelineLayoutCreateInfo;

typedef struct VkPipelineShaderStageCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkPipelineCreateFlags flags;
    VkShaderStageFlags stage;
    VkShaderModule module;
    const char* pName;
    const void* pSpecializationInfo;
} VkPipelineShaderStageCreateInfo;

typedef struct VkPipelineVertexInputStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t vertexBindingDescriptionCount;
    const void* pVertexBindingDescriptions;
    uint32_t vertexAttributeDescriptionCount;
    const void* pVertexAttributeDescriptions;
} VkPipelineVertexInputStateCreateInfo;

typedef struct VkPipelineInputAssemblyStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    VkPrimitiveTopology topology;
    VkBool32 primitiveRestartEnable;
} VkPipelineInputAssemblyStateCreateInfo;

typedef struct VkPipelineViewportStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t viewportCount;
    const VkViewport* pViewports;
    uint32_t scissorCount;
    const VkRect2D* pScissors;
} VkPipelineViewportStateCreateInfo;

typedef struct VkPipelineRasterizationStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    VkBool32 depthClampEnable;
    VkBool32 rasterizerDiscardEnable;
    VkPolygonMode polygonMode;
    VkCullModeFlags cullMode;
    VkFrontFace frontFace;
    VkBool32 depthBiasEnable;
    float depthBiasConstantFactor;
    float depthBiasClamp;
    float depthBiasSlopeFactor;
    float lineWidth;
} VkPipelineRasterizationStateCreateInfo;

typedef struct VkPipelineMultisampleStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    VkSampleCountFlagBits rasterizationSamples;
    VkBool32 sampleShadingEnable;
    float minSampleShading;
    const void* pSampleMask;
    VkBool32 alphaToCoverageEnable;
    VkBool32 alphaToOneEnable;
} VkPipelineMultisampleStateCreateInfo;

typedef struct VkPipelineColorBlendAttachmentState {
    VkBool32 blendEnable;
    uint32_t srcColorBlendFactor;
    uint32_t dstColorBlendFactor;
    uint32_t colorBlendOp;
    uint32_t srcAlphaBlendFactor;
    uint32_t dstAlphaBlendFactor;
    uint32_t alphaBlendOp;
    VkColorComponentFlags colorWriteMask;
} VkPipelineColorBlendAttachmentState;

typedef struct VkPipelineColorBlendStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    VkBool32 logicOpEnable;
    uint32_t logicOp;
    uint32_t attachmentCount;
    const VkPipelineColorBlendAttachmentState* pAttachments;
    float blendConstants[4];
} VkPipelineColorBlendStateCreateInfo;

typedef struct VkStencilOpState {
    VkStencilOp failOp;
    VkStencilOp passOp;
    VkStencilOp depthFailOp;
    VkCompareOp compareOp;
    uint32_t compareMask;
    uint32_t writeMask;
    uint32_t reference;
} VkStencilOpState;

typedef struct VkPipelineDepthStencilStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkPipelineDepthStencilStateCreateFlags flags;
    VkBool32 depthTestEnable;
    VkBool32 depthWriteEnable;
    VkCompareOp depthCompareOp;
    VkBool32 depthBoundsTestEnable;
    VkBool32 stencilTestEnable;
    VkStencilOpState front;
    VkStencilOpState back;
    float minDepthBounds;
    float maxDepthBounds;
} VkPipelineDepthStencilStateCreateInfo;

typedef struct VkPipelineDynamicStateCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t dynamicStateCount;
    const VkDynamicState* pDynamicStates;
} VkPipelineDynamicStateCreateInfo;

typedef struct VkGraphicsPipelineCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkPipelineCreateFlags flags;
    uint32_t stageCount;
    const VkPipelineShaderStageCreateInfo* pStages;
    const VkPipelineVertexInputStateCreateInfo* pVertexInputState;
    const VkPipelineInputAssemblyStateCreateInfo* pInputAssemblyState;
    const void* pTessellationState;
    const VkPipelineViewportStateCreateInfo* pViewportState;
    const VkPipelineRasterizationStateCreateInfo* pRasterizationState;
    const VkPipelineMultisampleStateCreateInfo* pMultisampleState;
    const void* pDepthStencilState;
    const VkPipelineColorBlendStateCreateInfo* pColorBlendState;
    const VkPipelineDynamicStateCreateInfo* pDynamicState;
    VkPipelineLayout layout;
    VkRenderPass renderPass;
    uint32_t subpass;
    VkPipeline basePipelineHandle;
    int32_t basePipelineIndex;
} VkGraphicsPipelineCreateInfo;

typedef struct VkAttachmentDescription {
    VkFlags flags;
    VkFormat format;
    VkSampleCountFlagBits samples;
    VkAttachmentLoadOp loadOp;
    VkAttachmentStoreOp storeOp;
    VkAttachmentLoadOp stencilLoadOp;
    VkAttachmentStoreOp stencilStoreOp;
    VkImageLayout initialLayout;
    VkImageLayout finalLayout;
} VkAttachmentDescription;

typedef struct VkAttachmentReference {
    uint32_t attachment;
    VkImageLayout layout;
} VkAttachmentReference;

typedef struct VkSubpassDescription {
    VkFlags flags;
    VkPipelineBindPoint pipelineBindPoint;
    uint32_t inputAttachmentCount;
    const VkAttachmentReference* pInputAttachments;
    uint32_t colorAttachmentCount;
    const VkAttachmentReference* pColorAttachments;
    const VkAttachmentReference* pResolveAttachments;
    const void* pDepthStencilAttachment;
    uint32_t preserveAttachmentCount;
    const uint32_t* pPreserveAttachments;
} VkSubpassDescription;

typedef struct VkRenderPassCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t attachmentCount;
    const VkAttachmentDescription* pAttachments;
    uint32_t subpassCount;
    const VkSubpassDescription* pSubpasses;
    uint32_t dependencyCount;
    const void* pDependencies;
} VkRenderPassCreateInfo;

typedef struct VkFramebufferCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    VkRenderPass renderPass;
    uint32_t attachmentCount;
    const VkImageView* pAttachments;
    uint32_t width;
    uint32_t height;
    uint32_t layers;
} VkFramebufferCreateInfo;

typedef struct VkRenderPassBeginInfo {
    VkStructureType sType;
    const void* pNext;
    VkRenderPass renderPass;
    VkFramebuffer framebuffer;
    VkRect2D renderArea;
    uint32_t clearValueCount;
    const void* pClearValues;
} VkRenderPassBeginInfo;

typedef struct VkDescriptorPoolSize {
    VkDescriptorType type;
    uint32_t descriptorCount;
} VkDescriptorPoolSize;

typedef struct VkDescriptorPoolCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t maxSets;
    uint32_t poolSizeCount;
    const VkDescriptorPoolSize* pPoolSizes;
} VkDescriptorPoolCreateInfo;

typedef struct VkDescriptorSetAllocateInfo {
    VkStructureType sType;
    const void* pNext;
    VkDescriptorPool descriptorPool;
    uint32_t descriptorSetCount;
    const VkDescriptorSetLayout* pSetLayouts;
} VkDescriptorSetAllocateInfo;

typedef struct VkDescriptorImageInfo {
    uint64_t sampler;
    VkImageView imageView;
    VkImageLayout imageLayout;
} VkDescriptorImageInfo;

typedef struct VkWriteDescriptorSet {
    VkStructureType sType;
    const void* pNext;
    VkDescriptorSet dstSet;
    uint32_t dstBinding;
    uint32_t dstArrayElement;
    uint32_t descriptorCount;
    VkDescriptorType descriptorType;
    const VkDescriptorImageInfo* pImageInfo;
    const void* pBufferInfo;
    const void* pTexelBufferView;
} VkWriteDescriptorSet;

/* ---- function pointers --------------------------------------------------- */
typedef VkResult (EE_VKAPI *PFN_vkCreateImageView)(
    VkDevice, const VkImageViewCreateInfo*, const void*, VkImageView*);
typedef void (EE_VKAPI *PFN_vkDestroyImageView)(VkDevice, VkImageView, const void*);
typedef VkResult (EE_VKAPI *PFN_vkCreateShaderModule)(
    VkDevice, const VkShaderModuleCreateInfo*, const void*, VkShaderModule*);
typedef void (EE_VKAPI *PFN_vkDestroyShaderModule)(VkDevice, VkShaderModule, const void*);
typedef VkResult (EE_VKAPI *PFN_vkCreateDescriptorSetLayout)(
    VkDevice, const VkDescriptorSetLayoutCreateInfo*, const void*,
    VkDescriptorSetLayout*);
typedef void (EE_VKAPI *PFN_vkDestroyDescriptorSetLayout)(
    VkDevice, VkDescriptorSetLayout, const void*);
typedef VkResult (EE_VKAPI *PFN_vkCreatePipelineLayout)(
    VkDevice, const VkPipelineLayoutCreateInfo*, const void*, VkPipelineLayout*);
typedef void (EE_VKAPI *PFN_vkDestroyPipelineLayout)(VkDevice, VkPipelineLayout, const void*);
typedef VkResult (EE_VKAPI *PFN_vkCreateGraphicsPipelines)(
    VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo*,
    const void*, VkPipeline*);
typedef void (EE_VKAPI *PFN_vkDestroyPipeline)(VkDevice, VkPipeline, const void*);
typedef VkResult (EE_VKAPI *PFN_vkCreateDescriptorPool)(
    VkDevice, const VkDescriptorPoolCreateInfo*, const void*, VkDescriptorPool*);
typedef void (EE_VKAPI *PFN_vkDestroyDescriptorPool)(VkDevice, VkDescriptorPool, const void*);
typedef VkResult (EE_VKAPI *PFN_vkAllocateDescriptorSets)(
    VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet*);
typedef void (EE_VKAPI *PFN_vkUpdateDescriptorSets)(
    VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const void*);
typedef VkResult (EE_VKAPI *PFN_vkCreateRenderPass)(
    VkDevice, const VkRenderPassCreateInfo*, const void*, VkRenderPass*);
typedef void (EE_VKAPI *PFN_vkDestroyRenderPass)(VkDevice, VkRenderPass, const void*);
typedef VkResult (EE_VKAPI *PFN_vkCreateFramebuffer)(
    VkDevice, const VkFramebufferCreateInfo*, const void*, VkFramebuffer*);
typedef void (EE_VKAPI *PFN_vkDestroyFramebuffer)(VkDevice, VkFramebuffer, const void*);
typedef void (EE_VKAPI *PFN_vkCmdBindPipeline)(VkCommandBuffer, VkPipelineBindPoint, VkPipeline);
typedef void (EE_VKAPI *PFN_vkCmdBindDescriptorSets)(
    VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t,
    const VkDescriptorSet*, uint32_t, const uint32_t*);
typedef void (EE_VKAPI *PFN_vkCmdSetViewport)(
    VkCommandBuffer, uint32_t, uint32_t, const VkViewport*);
typedef void (EE_VKAPI *PFN_vkCmdSetScissor)(
    VkCommandBuffer, uint32_t, uint32_t, const VkRect2D*);
typedef void (EE_VKAPI *PFN_vkCmdBeginRenderPass)(
    VkCommandBuffer, const VkRenderPassBeginInfo*, VkSubpassContents);
typedef void (EE_VKAPI *PFN_vkCmdEndRenderPass)(VkCommandBuffer);
typedef void (EE_VKAPI *PFN_vkCmdDraw)(
    VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t);
typedef void (EE_VKAPI *PFN_vkCmdPushConstants)(
    VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t,
    const void*);
struct ResolveLog {
    void (*fn)(int, const char*);
    void Say(int level, const char* text) const {
        if (fn) fn(level, text);
    }
};

class Resolve {
public:
    bool Init(ID3D9VkInteropDevice* interopDevice,
              const char* vsPath, const char* psPath,
              void (*logFn)(int, const char*), bool depth = false);
    bool Ready() const { return ready; }
    void Shutdown();
    bool ResolveFrame(VkImage source, VkImageLayout sourceLayout,
                      VkImage target, VkImageLayout targetLayout,
                      unsigned width, unsigned height, bool sourceSampleable);

private:
    struct SourceSlot {
        VkImage image;
        VkImage copyImage;
        VkDeviceMemory copyMemory;
        VkImageView view;
        VkDescriptorSet set;
        unsigned width;
        unsigned height;
        bool firstUse;
        bool sampleable;
    };
    struct TargetSlot {
        VkImage image;
        VkImageView view;
        VkFramebuffer framebuffer;
        unsigned width;
        unsigned height;
    };

    SourceSlot* FindSource(VkImage image);
    SourceSlot* CreateSource(VkImage image, unsigned width, unsigned height,
                             bool sampleable);

    static const unsigned kSlots = 4;
    static const unsigned kCommandSlots = 3;

    ResolveLog log;
    bool ready = false;
    bool failed = false;
    bool depthMode = false;

    ID3D9VkInteropDevice* interop = NULL;
    VkInstance instance = NULL;
    VkPhysicalDevice physical = NULL;
    VkDevice device = NULL;
    VkQueue queue = NULL;
    uint32_t queueFamily = 0;
    HMODULE vulkanModule = NULL;
    PFN_vkGetInstanceProcAddr getInstanceProc = NULL;
    PFN_vkGetDeviceProcAddr getDeviceProc = NULL;

    PFN_vkCreateImageView createImageView = NULL;
    PFN_vkDestroyImageView destroyImageView = NULL;
    PFN_vkCreateShaderModule createShaderModule = NULL;
    PFN_vkDestroyShaderModule destroyShaderModule = NULL;
    PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout = NULL;
    PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout = NULL;
    PFN_vkCreatePipelineLayout createPipelineLayout = NULL;
    PFN_vkDestroyPipelineLayout destroyPipelineLayout = NULL;
    PFN_vkCreateGraphicsPipelines createGraphicsPipelines = NULL;
    PFN_vkDestroyPipeline destroyPipeline = NULL;
    PFN_vkCreateDescriptorPool createDescriptorPool = NULL;
    PFN_vkDestroyDescriptorPool destroyDescriptorPool = NULL;
    PFN_vkAllocateDescriptorSets allocateDescriptorSets = NULL;
    PFN_vkUpdateDescriptorSets updateDescriptorSets = NULL;
    PFN_vkCreateRenderPass createRenderPass = NULL;
    PFN_vkDestroyRenderPass destroyRenderPass = NULL;
    PFN_vkCreateFramebuffer createFramebuffer = NULL;
    PFN_vkDestroyFramebuffer destroyFramebuffer = NULL;
    PFN_vkCmdBindPipeline cmdBindPipeline = NULL;
    PFN_vkCmdBindDescriptorSets cmdBindDescriptorSets = NULL;
    PFN_vkCmdSetViewport cmdSetViewport = NULL;
    PFN_vkCmdSetScissor cmdSetScissor = NULL;
    PFN_vkCmdBeginRenderPass cmdBeginRenderPass = NULL;
    PFN_vkCmdEndRenderPass cmdEndRenderPass = NULL;
    PFN_vkCmdDraw cmdDraw = NULL;
    PFN_vkCmdPushConstants cmdPushConstants = NULL;
    PFN_vkCreateImage createImage = NULL;
    PFN_vkDestroyImage destroyImage = NULL;
    PFN_vkGetImageMemoryRequirements getImageMemoryRequirements = NULL;
    PFN_vkAllocateMemory allocateMemory = NULL;
    PFN_vkFreeMemory freeMemory = NULL;
    PFN_vkBindImageMemory bindImageMemory = NULL;
    PFN_vkCmdCopyImage cmdCopyImage = NULL;
    PFN_vkGetPhysicalDeviceMemoryProperties getMemoryProperties = NULL;
    VkPhysicalDeviceMemoryProperties memoryProperties = {};
    PFN_vkCreateCommandPool createCommandPool = NULL;
    PFN_vkDestroyCommandPool destroyCommandPool = NULL;
    PFN_vkAllocateCommandBuffers allocateCommandBuffers = NULL;
    PFN_vkBeginCommandBuffer beginCommandBuffer = NULL;
    PFN_vkEndCommandBuffer endCommandBuffer = NULL;
    PFN_vkResetCommandBuffer resetCommandBuffer = NULL;
    PFN_vkQueueSubmit queueSubmit = NULL;
    PFN_vkCreateFence createFence = NULL;
    PFN_vkDestroyFence destroyFence = NULL;
    PFN_vkWaitForFences waitForFences = NULL;
    PFN_vkResetFences resetFences = NULL;
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier = NULL;

    VkShaderModule vertexShader = 0;
    VkShaderModule pixelShader = 0;
    VkDescriptorSetLayout setLayout = 0;
    VkPipelineLayout pipelineLayout = 0;
    VkPipeline pipeline = 0;
    VkDescriptorPool descriptorPool = 0;
    VkRenderPass renderPass = 0;
    VkCommandPool commandPool = 0;
    VkCommandBuffer commandBuffers[kCommandSlots] = {};
    VkFence fences[kCommandSlots] = {};
    bool fenceUsed[kCommandSlots] = {};
    unsigned commandSlot = 0;

    SourceSlot sources[kSlots] = {};
    TargetSlot targets[kSlots] = {};
};

inline bool ReadBlob(const char* path, std::vector<uint8_t>* out) {
    FILE* file = NULL;
    if (fopen_s(&file, path, "rb") != 0 || !file) {
        return false;
    }
    fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (size <= 0) {
        fclose(file);
        return false;
    }
    out->resize((size_t)size);
    const bool ok = fread(&(*out)[0], 1, (size_t)size, file) == (size_t)size;
    fclose(file);
    return ok;
}

inline VkImageViewCreateInfo MakeImageViewInfo(
    VkImage image, VkFormat format,
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
    VkImageViewCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
    info.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
    info.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
    info.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
    info.subresourceRange.aspectMask = aspect;
    info.subresourceRange.baseMipLevel = 0;
    info.subresourceRange.levelCount = 1;
    info.subresourceRange.baseArrayLayer = 0;
    info.subresourceRange.layerCount = 1;
    return info;
}

inline void ImageBarrier(VkCommandBuffer cb, VkImage image,
                         VkImageLayout from, VkImageLayout to,
                         VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
                         VkPipelineStageFlags dstStage, VkAccessFlags dstAccess);

inline Resolve::SourceSlot* Resolve::FindSource(VkImage image) {
    for (unsigned i = 0; i < kSlots; ++i) {
        if (sources[i].image == image && image) {
            return &sources[i];
        }
    }
    return NULL;
}

inline Resolve::SourceSlot* Resolve::CreateSource(VkImage image,
                                                  unsigned width,
                                                  unsigned height,
                                                  bool sampleable) {
    for (unsigned i = 0; i < kSlots; ++i) {
        if (!sources[i].image) {
            SourceSlot& slot = sources[i];

            const VkFormat format = depthMode
                ? VK_FORMAT_D24_UNORM_S8_UINT_LOCAL
                : VK_FORMAT_R16G16B16A16_SFLOAT_LOCAL;
            const VkImageAspectFlags aspect = depthMode
                ? VK_IMAGE_ASPECT_DEPTH_BIT
                : VK_IMAGE_ASPECT_COLOR_BIT;
            VkImage viewImage = image;
            if (!sampleable) {
                VkImageCreateInfo imageInfo = {};
                imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
                imageInfo.imageType = VK_IMAGE_TYPE_2D;
                imageInfo.format = format;
                imageInfo.extent.width = width;
                imageInfo.extent.height = height;
                imageInfo.extent.depth = 1;
                imageInfo.mipLevels = 1;
                imageInfo.arrayLayers = 1;
                imageInfo.samples = VK_SAMPLE_COUNT_4_BIT;
                imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
                imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                  VK_IMAGE_USAGE_SAMPLED_BIT;
                imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                if (!createImage || FAILED(createImage(device, &imageInfo, NULL,
                                                       &slot.copyImage)) ||
                    !slot.copyImage) {
                    log.Say(kLogError, "msaa resolve: staging image failed");
                    return NULL;
                }
                VkMemoryRequirements requirements = {};
                getImageMemoryRequirements(device, slot.copyImage,
                                           &requirements);
                VkMemoryAllocateInfo allocation = {};
                allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                allocation.allocationSize = requirements.size;
                allocation.memoryTypeIndex =
                    FindMemoryType(memoryProperties,
                                   requirements.memoryTypeBits);
                if (allocation.memoryTypeIndex == UINT32_MAX ||
                    FAILED(allocateMemory(device, &allocation, NULL,
                                          &slot.copyMemory)) ||
                    FAILED(bindImageMemory(device, slot.copyImage,
                                           slot.copyMemory, 0))) {
                    log.Say(kLogError, "msaa resolve: staging memory failed");
                    if (slot.copyImage && destroyImage) {
                        destroyImage(device, slot.copyImage, NULL);
                    }
                    slot.copyImage = 0;
                    slot.copyMemory = 0;
                    return NULL;
                }
                viewImage = slot.copyImage;
            }

            VkImageViewCreateInfo viewInfo =
                MakeImageViewInfo(viewImage, format, aspect);
            if (FAILED(createImageView(device, &viewInfo, NULL, &slot.view)) ||
                !slot.view) {
                log.Say(kLogError, "msaa resolve: source view failed");
                return NULL;
            }
            VkDescriptorSetAllocateInfo alloc = {};
            alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            alloc.descriptorPool = descriptorPool;
            alloc.descriptorSetCount = 1;
            alloc.pSetLayouts = &setLayout;
            if (FAILED(allocateDescriptorSets(device, &alloc, &slot.set)) ||
                !slot.set) {
                log.Say(kLogError, "msaa resolve: source set failed");
                destroyImageView(device, slot.view, NULL);
                slot.view = 0;
                return NULL;
            }
            VkDescriptorImageInfo descriptor = {};
            descriptor.imageView = slot.view;
            descriptor.imageLayout = depthMode
                ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            VkWriteDescriptorSet write = {};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = slot.set;
            write.dstBinding = 0;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            write.pImageInfo = &descriptor;
            updateDescriptorSets(device, 1, &write, 0, NULL);
            slot.image = image;
            slot.width = width;
            slot.height = height;
            slot.firstUse = true;
            slot.sampleable = sampleable;
            return &slot;
        }
    }
    return NULL;
}

inline bool Resolve::Init(ID3D9VkInteropDevice* interopDevice,
                          const char* vsPath, const char* psPath,
                          void (*logFn)(int, const char*), bool depth) {
    log.fn = logFn;
    interop = interopDevice;
    depthMode = depth;
    if (!interop || failed) {
        return false;
    }
    interop->GetVulkanHandles(&instance, &physical, &device);
    void* queueRaw = NULL;
    uint32_t queueIndex = 0;
    interop->GetSubmissionQueue(&queueRaw, &queueIndex, &queueFamily);
    queue = (VkQueue)queueRaw;
    if (!instance || !physical || !device || !queue) {
        log.Say(kLogError, "msaa resolve: no Vulkan handles/queue");
        failed = true;
        return false;
    }
    vulkanModule = LoadLibraryA("vulkan-1.dll");
    getInstanceProc = vulkanModule
        ? (PFN_vkGetInstanceProcAddr)GetProcAddress(vulkanModule,
                                                    "vkGetInstanceProcAddr")
        : NULL;
    if (!getInstanceProc) {
        log.Say(kLogError, "msaa resolve: vkGetInstanceProcAddr missing");
        failed = true;
        return false;
    }
    getDeviceProc = (PFN_vkGetDeviceProcAddr)
        getInstanceProc(instance, "vkGetDeviceProcAddr");
    if (!getDeviceProc) {
        log.Say(kLogError, "msaa resolve: vkGetDeviceProcAddr missing");
        failed = true;
        return false;
    }
    getMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)
        getInstanceProc(instance, "vkGetPhysicalDeviceMemoryProperties");
    if (getMemoryProperties) {
        getMemoryProperties(physical, &memoryProperties);
    }

    createImageView = (PFN_vkCreateImageView)
        getDeviceProc(device, "vkCreateImageView");
    destroyImageView = (PFN_vkDestroyImageView)
        getDeviceProc(device, "vkDestroyImageView");
    createShaderModule = (PFN_vkCreateShaderModule)
        getDeviceProc(device, "vkCreateShaderModule");
    destroyShaderModule = (PFN_vkDestroyShaderModule)
        getDeviceProc(device, "vkDestroyShaderModule");
    createDescriptorSetLayout = (PFN_vkCreateDescriptorSetLayout)
        getDeviceProc(device, "vkCreateDescriptorSetLayout");
    destroyDescriptorSetLayout = (PFN_vkDestroyDescriptorSetLayout)
        getDeviceProc(device, "vkDestroyDescriptorSetLayout");
    createPipelineLayout = (PFN_vkCreatePipelineLayout)
        getDeviceProc(device, "vkCreatePipelineLayout");
    destroyPipelineLayout = (PFN_vkDestroyPipelineLayout)
        getDeviceProc(device, "vkDestroyPipelineLayout");
    createGraphicsPipelines = (PFN_vkCreateGraphicsPipelines)
        getDeviceProc(device, "vkCreateGraphicsPipelines");
    destroyPipeline = (PFN_vkDestroyPipeline)
        getDeviceProc(device, "vkDestroyPipeline");
    createDescriptorPool = (PFN_vkCreateDescriptorPool)
        getDeviceProc(device, "vkCreateDescriptorPool");
    destroyDescriptorPool = (PFN_vkDestroyDescriptorPool)
        getDeviceProc(device, "vkDestroyDescriptorPool");
    allocateDescriptorSets = (PFN_vkAllocateDescriptorSets)
        getDeviceProc(device, "vkAllocateDescriptorSets");
    updateDescriptorSets = (PFN_vkUpdateDescriptorSets)
        getDeviceProc(device, "vkUpdateDescriptorSets");
    createRenderPass = (PFN_vkCreateRenderPass)
        getDeviceProc(device, "vkCreateRenderPass");
    destroyRenderPass = (PFN_vkDestroyRenderPass)
        getDeviceProc(device, "vkDestroyRenderPass");
    createFramebuffer = (PFN_vkCreateFramebuffer)
        getDeviceProc(device, "vkCreateFramebuffer");
    destroyFramebuffer = (PFN_vkDestroyFramebuffer)
        getDeviceProc(device, "vkDestroyFramebuffer");
    cmdBindPipeline = (PFN_vkCmdBindPipeline)
        getDeviceProc(device, "vkCmdBindPipeline");
    cmdBindDescriptorSets = (PFN_vkCmdBindDescriptorSets)
        getDeviceProc(device, "vkCmdBindDescriptorSets");
    cmdSetViewport = (PFN_vkCmdSetViewport)
        getDeviceProc(device, "vkCmdSetViewport");
    cmdSetScissor = (PFN_vkCmdSetScissor)
        getDeviceProc(device, "vkCmdSetScissor");
    cmdBeginRenderPass = (PFN_vkCmdBeginRenderPass)
        getDeviceProc(device, "vkCmdBeginRenderPass");
    cmdEndRenderPass = (PFN_vkCmdEndRenderPass)
        getDeviceProc(device, "vkCmdEndRenderPass");
    cmdDraw = (PFN_vkCmdDraw)getDeviceProc(device, "vkCmdDraw");
    cmdPushConstants = (PFN_vkCmdPushConstants)
        getDeviceProc(device, "vkCmdPushConstants");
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
    resetCommandBuffer = (PFN_vkResetCommandBuffer)
        getDeviceProc(device, "vkResetCommandBuffer");
    queueSubmit = (PFN_vkQueueSubmit)getDeviceProc(device, "vkQueueSubmit");
    createFence = (PFN_vkCreateFence)getDeviceProc(device, "vkCreateFence");
    destroyFence = (PFN_vkDestroyFence)getDeviceProc(device, "vkDestroyFence");
    waitForFences = (PFN_vkWaitForFences)getDeviceProc(device, "vkWaitForFences");
    resetFences = (PFN_vkResetFences)getDeviceProc(device, "vkResetFences");
    cmdPipelineBarrier = (PFN_vkCmdPipelineBarrier)
        getDeviceProc(device, "vkCmdPipelineBarrier");
    createImage = (PFN_vkCreateImage)getDeviceProc(device, "vkCreateImage");
    destroyImage = (PFN_vkDestroyImage)
        getDeviceProc(device, "vkDestroyImage");
    getImageMemoryRequirements = (PFN_vkGetImageMemoryRequirements)
        getDeviceProc(device, "vkGetImageMemoryRequirements");
    allocateMemory = (PFN_vkAllocateMemory)
        getDeviceProc(device, "vkAllocateMemory");
    freeMemory = (PFN_vkFreeMemory)getDeviceProc(device, "vkFreeMemory");
    bindImageMemory = (PFN_vkBindImageMemory)
        getDeviceProc(device, "vkBindImageMemory");
    cmdCopyImage = (PFN_vkCmdCopyImage)
        getDeviceProc(device, "vkCmdCopyImage");

    if (!createImageView || !destroyImageView || !createShaderModule ||
        !createDescriptorSetLayout || !createPipelineLayout ||
        !createGraphicsPipelines || !createDescriptorPool ||
        !allocateDescriptorSets || !updateDescriptorSets || !createRenderPass ||
        !createFramebuffer || !cmdBindPipeline || !cmdBindDescriptorSets ||
        !cmdSetViewport || !cmdSetScissor || !cmdBeginRenderPass ||
        !cmdEndRenderPass || !cmdDraw || !cmdPushConstants ||
        !createCommandPool || !allocateCommandBuffers || !beginCommandBuffer ||
        !endCommandBuffer || !queueSubmit || !createFence || !waitForFences ||
        !resetFences || !cmdPipelineBarrier || !createImage ||
        !getImageMemoryRequirements || !allocateMemory || !bindImageMemory ||
        !cmdCopyImage) {
        log.Say(kLogError, "msaa resolve: missing Vulkan entry points");
        failed = true;
        return false;
    }

    std::vector<uint8_t> vsBlob;
    std::vector<uint8_t> psBlob;
    if (!ReadBlob(vsPath, &vsBlob) || !ReadBlob(psPath, &psBlob)) {
        log.Say(kLogError, "msaa resolve: SPIR-V blobs missing");
        failed = true;
        return false;
    }
    VkShaderModuleCreateInfo moduleInfo = {};
    moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    moduleInfo.codeSize = vsBlob.size();
    moduleInfo.pCode = (const uint32_t*)vsBlob.data();
    if (FAILED(createShaderModule(device, &moduleInfo, NULL, &vertexShader))) {
        log.Say(kLogError, "msaa resolve: vertex shader module failed");
        failed = true;
        return false;
    }
    moduleInfo.codeSize = psBlob.size();
    moduleInfo.pCode = (const uint32_t*)psBlob.data();
    if (FAILED(createShaderModule(device, &moduleInfo, NULL, &pixelShader))) {
        log.Say(kLogError, "msaa resolve: pixel shader module failed");
        failed = true;
        return false;
    }

    VkDescriptorSetLayoutBinding binding = {};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo layoutInfo = {};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    if (FAILED(createDescriptorSetLayout(device, &layoutInfo, NULL,
                                         &setLayout))) {
        log.Say(kLogError, "msaa resolve: descriptor layout failed");
        failed = true;
        return false;
    }

    VkPipelineLayoutCreateInfo pipelineInfo = {};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineInfo.setLayoutCount = 1;
    pipelineInfo.pSetLayouts = &setLayout;
    if (FAILED(createPipelineLayout(device, &pipelineInfo, NULL,
                                    &pipelineLayout))) {
        log.Say(kLogError, "msaa resolve: pipeline layout failed");
        failed = true;
        return false;
    }

    VkAttachmentDescription attachment = {};
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    VkAttachmentReference attachmentRef = {};
    attachmentRef.attachment = 0;
    VkSubpassDescription subpass = {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (depthMode) {
        attachment.format = VK_FORMAT_D24_UNORM_S8_UINT_LOCAL;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        attachmentRef.layout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        subpass.colorAttachmentCount = 0;
        subpass.pColorAttachments = NULL;
        subpass.pDepthStencilAttachment = &attachmentRef;
    } else {
        attachment.format = VK_FORMAT_R16G16B16A16_SFLOAT_LOCAL;
        attachment.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
        attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        attachmentRef.layout = VK_IMAGE_LAYOUT_GENERAL;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &attachmentRef;
    }
    VkRenderPassCreateInfo renderInfo = {};
    renderInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderInfo.attachmentCount = 1;
    renderInfo.pAttachments = &attachment;
    renderInfo.subpassCount = 1;
    renderInfo.pSubpasses = &subpass;
    if (FAILED(createRenderPass(device, &renderInfo, NULL, &renderPass))) {
        log.Say(kLogError, "msaa resolve: render pass failed");
        failed = true;
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexShader;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = pixelShader;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vertexInput = {};
    vertexInput.sType =
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly = {};
    assembly.sType =
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewportState = {};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster = {};
    raster.sType =
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample = {};
    multisample.sType =
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blendAttachment = {};
    blendAttachment.colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineDepthStencilStateCreateInfo depthStencil = {};
    depthStencil.sType =
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = 1;
    depthStencil.depthWriteEnable = 1;
    depthStencil.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    depthStencil.depthBoundsTestEnable = 0;
    depthStencil.stencilTestEnable = 0;
    VkPipelineColorBlendStateCreateInfo blend = {};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = depthMode ? 0u : 1u;
    blend.pAttachments = depthMode ? NULL : &blendAttachment;
    const VkDynamicState dynamicStates[2] = {
        VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;
    VkGraphicsPipelineCreateInfo graphics = {};
    graphics.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    graphics.stageCount = 2;
    graphics.pStages = stages;
    graphics.pVertexInputState = &vertexInput;
    graphics.pInputAssemblyState = &assembly;
    graphics.pViewportState = &viewportState;
    graphics.pRasterizationState = &raster;
    graphics.pMultisampleState = &multisample;
    graphics.pDepthStencilState = depthMode ? &depthStencil : NULL;
    graphics.pColorBlendState = &blend;
    graphics.pDynamicState = &dynamic;
    graphics.layout = pipelineLayout;
    graphics.renderPass = renderPass;
    graphics.subpass = 0;
    if (FAILED(createGraphicsPipelines(device, 0, 1, &graphics, NULL,
                                       &pipeline)) || !pipeline) {
        log.Say(kLogError, "msaa resolve: graphics pipeline failed");
        failed = true;
        return false;
    }

    VkDescriptorPoolSize poolSize = {};
    poolSize.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    poolSize.descriptorCount = kSlots;
    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kSlots;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (FAILED(createDescriptorPool(device, &poolInfo, NULL,
                                    &descriptorPool))) {
        log.Say(kLogError, "msaa resolve: descriptor pool failed");
        failed = true;
        return false;
    }

    VkCommandPoolCreateInfo commandPoolInfo = {};
    commandPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    commandPoolInfo.queueFamilyIndex = queueFamily;
    if (FAILED(createCommandPool(device, &commandPoolInfo, NULL,
                                 &commandPool))) {
        log.Say(kLogError, "msaa resolve: command pool failed");
        failed = true;
        return false;
    }
    VkCommandBufferAllocateInfo allocInfo = {};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = commandPool;
    allocInfo.level = 0; /* primary */
    allocInfo.commandBufferCount = kCommandSlots;
    if (FAILED(allocateCommandBuffers(device, &allocInfo, commandBuffers))) {
        log.Say(kLogError, "msaa resolve: command buffers failed");
        failed = true;
        return false;
    }
    for (unsigned i = 0; i < kCommandSlots; ++i) {
        VkFenceCreateInfo fenceInfo = {};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (FAILED(createFence(device, &fenceInfo, NULL, &fences[i]))) {
            log.Say(kLogError, "msaa resolve: fence failed");
            failed = true;
            return false;
        }
    }
    ready = true;
    log.Say(kLogInfo, "msaa resolve: Vulkan pipeline ready");
    return true;
}

inline void Resolve::Shutdown() {
    if (!device) {
        return;
    }
    /* The device may still be executing a resolve; make sure the fences are
       done before the twins and views they reference go away. */
    if (interop) {
        interop->FlushRenderingCommands();
    }
    for (unsigned i = 0; i < kCommandSlots; ++i) {
        if (fenceUsed[i] && fences[i] && waitForFences) {
            waitForFences(device, 1, &fences[i], 1, 1000000000ull);
            fenceUsed[i] = false;
        }
    }
    for (unsigned i = 0; i < kSlots; ++i) {
        if (sources[i].view && destroyImageView) {
            destroyImageView(device, sources[i].view, NULL);
        }
        if (sources[i].copyImage && destroyImage) {
            destroyImage(device, sources[i].copyImage, NULL);
        }
        if (sources[i].copyMemory && freeMemory) {
            freeMemory(device, sources[i].copyMemory, NULL);
        }
        if (targets[i].framebuffer && destroyFramebuffer) {
            destroyFramebuffer(device, targets[i].framebuffer, NULL);
        }
        if (targets[i].view && destroyImageView) {
            destroyImageView(device, targets[i].view, NULL);
        }
        sources[i] = SourceSlot();
        targets[i] = TargetSlot();
    }
    if (descriptorPool && destroyDescriptorPool) {
        destroyDescriptorPool(device, descriptorPool, NULL);
    }
    if (commandPool && destroyCommandPool) {
        destroyCommandPool(device, commandPool, NULL);
    }
    for (unsigned i = 0; i < kCommandSlots; ++i) {
        if (fences[i] && destroyFence) {
            destroyFence(device, fences[i], NULL);
        }
        fences[i] = 0;
        commandBuffers[i] = 0;
    }
    if (pipeline && destroyPipeline) {
        destroyPipeline(device, pipeline, NULL);
    }
    if (renderPass && destroyRenderPass) {
        destroyRenderPass(device, renderPass, NULL);
    }
    if (pixelShader && destroyShaderModule) {
        destroyShaderModule(device, pixelShader, NULL);
    }
    if (vertexShader && destroyShaderModule) {
        destroyShaderModule(device, vertexShader, NULL);
    }
    if (pipelineLayout && destroyPipelineLayout) {
        destroyPipelineLayout(device, pipelineLayout, NULL);
    }
    if (setLayout && destroyDescriptorSetLayout) {
        destroyDescriptorSetLayout(device, setLayout, NULL);
    }
    if (vulkanModule) {
        FreeLibrary(vulkanModule);
    }
    pipeline = 0;
    renderPass = 0;
    pixelShader = 0;
    vertexShader = 0;
    pipelineLayout = 0;
    setLayout = 0;
    descriptorPool = 0;
    commandPool = 0;
    vulkanModule = NULL;
    device = NULL;
    instance = NULL;
    physical = NULL;
    queue = NULL;
    interop = NULL;
    ready = false;
    failed = false;
}

inline bool Resolve::ResolveFrame(VkImage source, VkImageLayout sourceLayout,
                                 VkImage target, VkImageLayout targetLayout,
                                 unsigned width, unsigned height,
                                 bool sourceSampleable) {
    if (!ready || !source || !target || !width || !height) {
        return false;
    }
    const VkFormat format = depthMode
        ? VK_FORMAT_D24_UNORM_S8_UINT_LOCAL
        : VK_FORMAT_R16G16B16A16_SFLOAT_LOCAL;
    const VkImageAspectFlags aspect = depthMode
        ? VK_IMAGE_ASPECT_DEPTH_BIT
        : VK_IMAGE_ASPECT_COLOR_BIT;
    const VkImageLayout sourceReadLayout = depthMode
        ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    SourceSlot* sourceSlot = FindSource(source);
    if (!sourceSlot) {
        sourceSlot = CreateSource(source, width, height, sourceSampleable);
        if (!sourceSlot) {
            return false;
        }
    }
    if (sourceSlot->width != width || sourceSlot->height != height) {
        return false;
    }
    TargetSlot* targetSlot = NULL;
    for (unsigned i = 0; i < kSlots; ++i) {
        if (targets[i].image == target && target && targets[i].framebuffer) {
            targetSlot = &targets[i];
            break;
        }
    }
    if (!targetSlot) {
        for (unsigned i = 0; i < kSlots; ++i) {
            if (!targets[i].image) {
                TargetSlot& slot = targets[i];
                VkImageViewCreateInfo viewInfo =
                    MakeImageViewInfo(target, format, aspect);
                if (FAILED(createImageView(device, &viewInfo, NULL,
                                           &slot.view)) || !slot.view) {
                    log.Say(kLogError, "msaa resolve: target view failed");
                    return false;
                }
                VkFramebufferCreateInfo fbInfo = {};
                fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
                fbInfo.renderPass = renderPass;
                fbInfo.attachmentCount = 1;
                fbInfo.pAttachments = &slot.view;
                fbInfo.width = width;
                fbInfo.height = height;
                fbInfo.layers = 1;
                if (FAILED(createFramebuffer(device, &fbInfo, NULL,
                                             &slot.framebuffer)) ||
                    !slot.framebuffer) {
                    log.Say(kLogError, "msaa resolve: framebuffer failed");
                    destroyImageView(device, slot.view, NULL);
                    slot.view = 0;
                    return false;
                }
                slot.image = target;
                slot.width = width;
                slot.height = height;
                targetSlot = &slot;
                break;
            }
        }
    }
    if (!targetSlot) {
        return false;
    }
    if (targetSlot->width != width || targetSlot->height != height) {
        return false;
    }

    const unsigned slotIndex = commandSlot;
    commandSlot = (commandSlot + 1) % kCommandSlots;
    if (fenceUsed[slotIndex]) {
        if (waitForFences(device, 1, &fences[slotIndex], 1, 1000000000ull) !=
            VK_SUCCESS) {
            log.Say(kLogWarn, "msaa resolve: fence timeout, skipping frame");
            return false;
        }
        resetFences(device, 1, &fences[slotIndex]);
    }
    VkCommandBuffer cb = commandBuffers[slotIndex];
    resetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo begin = {};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (beginCommandBuffer(cb, &begin) != VK_SUCCESS) {
        return false;
    }

    const bool sampleable = sourceSlot->sampleable;
    VkImageMemoryBarrier barriers[3] = {};
    unsigned barrierCount = 0;

    /* Source: readable by the resolve shader directly when the twin carries
       SAMPLED, otherwise copied into the staging image first. */
    barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barriers[0].srcAccessMask =
        VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    barriers[0].dstAccessMask = sampleable ? VK_ACCESS_SHADER_READ_BIT
                                           : VK_ACCESS_TRANSFER_READ_BIT;
    barriers[0].oldLayout = sourceLayout;
    barriers[0].newLayout = sampleable
        ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].image = source;
    barriers[0].subresourceRange.aspectMask = aspect;
    barriers[0].subresourceRange.levelCount = 1;
    barriers[0].subresourceRange.layerCount = 1;
    barrierCount = 1;

    if (!sampleable) {
        barriers[barrierCount].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barriers[barrierCount].srcAccessMask = sourceSlot->firstUse
            ? 0
            : (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        barriers[barrierCount].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barriers[barrierCount].oldLayout = sourceSlot->firstUse
            ? VK_IMAGE_LAYOUT_UNDEFINED
            : sourceReadLayout;
        barriers[barrierCount].newLayout =
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barriers[barrierCount].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[barrierCount].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[barrierCount].image = sourceSlot->copyImage;
        barriers[barrierCount].subresourceRange.aspectMask = aspect;
        barriers[barrierCount].subresourceRange.levelCount = 1;
        barriers[barrierCount].subresourceRange.layerCount = 1;
        ++barrierCount;
    }

    if (!depthMode) {
        barriers[barrierCount].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barriers[barrierCount].srcAccessMask =
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        barriers[barrierCount].dstAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        barriers[barrierCount].oldLayout = targetLayout;
        barriers[barrierCount].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[barrierCount].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[barrierCount].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[barrierCount].image = target;
        barriers[barrierCount].subresourceRange.aspectMask =
            VK_IMAGE_ASPECT_COLOR_BIT;
        barriers[barrierCount].subresourceRange.levelCount = 1;
        barriers[barrierCount].subresourceRange.layerCount = 1;
        ++barrierCount;
    }
    cmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                       barrierCount, barriers);

    if (!sampleable) {
        /* Copy all four samples of the render-target image into the staging
           image that our pipeline can sample. */
        VkImageCopy region = {};
        region.srcSubresource.aspectMask = aspect;
        region.srcSubresource.layerCount = 1;
        region.dstSubresource.aspectMask = aspect;
        region.dstSubresource.layerCount = 1;
        region.extent.width = width;
        region.extent.height = height;
        region.extent.depth = 1;
        cmdCopyImage(cb, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     sourceSlot->copyImage,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        sourceSlot->firstUse = false;

        VkImageMemoryBarrier stagingBarrier = {};
        stagingBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        stagingBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        stagingBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        stagingBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        stagingBarrier.newLayout = sourceReadLayout;
        stagingBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        stagingBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        stagingBarrier.image = sourceSlot->copyImage;
        stagingBarrier.subresourceRange.aspectMask = aspect;
        stagingBarrier.subresourceRange.levelCount = 1;
        stagingBarrier.subresourceRange.layerCount = 1;
        cmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                           NULL, 1, &stagingBarrier);
    }

    VkViewport viewport = {0.0f, 0.0f, (float)width, (float)height, 0.0f,
                           1.0f};
    VkRect2D scissor = {{0, 0}, {width, height}};
    cmdSetViewport(cb, 0, 1, &viewport);
    cmdSetScissor(cb, 0, 1, &scissor);
    VkRenderPassBeginInfo pass = {};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = renderPass;
    pass.framebuffer = targetSlot->framebuffer;
    pass.renderArea.offset.x = 0;
    pass.renderArea.offset.y = 0;
    pass.renderArea.extent.width = width;
    pass.renderArea.extent.height = height;
    cmdBeginRenderPass(cb, &pass, VK_SUBPASS_CONTENTS_INLINE);
    cmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    cmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                          0, 1, &sourceSlot->set, 0, NULL);
    cmdDraw(cb, 3, 1, 0, 0);
    cmdEndRenderPass(cb);

    /* Make the resolved texture visible to the engine's next passes and put
       the DXVK-owned image back into the layout it tracks. */
    unsigned finalCount = 0;
    if (!depthMode) {
        barriers[finalCount].image = target;
        barriers[finalCount].srcAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        barriers[finalCount].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                             VK_ACCESS_MEMORY_WRITE_BIT;
        barriers[finalCount].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[finalCount].newLayout = targetLayout;
        ++finalCount;
    }
    barriers[finalCount].image = source;
    barriers[finalCount].srcAccessMask = sampleable
        ? VK_ACCESS_SHADER_READ_BIT
        : VK_ACCESS_TRANSFER_READ_BIT;
    barriers[finalCount].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                         VK_ACCESS_MEMORY_WRITE_BIT;
    barriers[finalCount].oldLayout = sampleable
        ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[finalCount].newLayout = sourceLayout;
    ++finalCount;
    cmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                       finalCount, barriers);
    if (endCommandBuffer(cb) != VK_SUCCESS) {
        return false;
    }

    VkSubmitInfo submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    interop->LockSubmissionQueue();
    const VkResult result = queueSubmit(queue, 1, &submit, fences[slotIndex]);
    interop->ReleaseSubmissionQueue();
    if (result != VK_SUCCESS) {
        log.Say(kLogError, "msaa resolve: submit failed");
        return false;
    }
    fenceUsed[slotIndex] = true;
    return true;
}

} // namespace ee_msaa
