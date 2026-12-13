/* ---------------------------------------------------------------------------
   Enslaved Enhanced - 32/64-bit upscaler IPC protocol
   ---------------------------------------------------------------------------
   The 32-bit game and the 64-bit helper exchange one small packet over a named
   pipe. NT handles are process-local, so the helper duplicates its D3D12
   texture/fence handles into the game process and sends the duplicated values;
   the game imports those handles with DXVK's Vulkan external-memory path.

   The helper owns two shared RGBA16F textures (input and output) and one shared
   timeline fence. The zero-upscale round trip is:

       helper: signal RESOURCES_READY (1)
       game:   wait 1, write input, host-signal INPUT_READY (2)
       helper: wait 2, copy input -> output, signal OUTPUT_READY (3)
       game:   wait 3, read output, host-signal FINISHED (4)

   This header is shared by the 32-bit plugin and the 64-bit helper. Keep it
   free of platform-specific includes beyond stdint.h.
   --------------------------------------------------------------------------- */
#ifndef EE_UPSCALER_PROTOCOL_H
#define EE_UPSCALER_PROTOCOL_H

#include <stdint.h>

#define EE_UPSCALER_PIPE_NAME "\\\\.\\pipe\\EnslavedEnhancedUpscaler"
#define EE_UPSCALER_MAGIC 0x50554545u   /* 'EEUP' */
#define EE_UPSCALER_VERSION 6u

/* Shared-fence timeline values. Both sides use this sequence. */
#define EE_UPSCALER_VALUE_RESOURCES_READY 1u  /* helper -> game */
#define EE_UPSCALER_VALUE_INPUT_READY     2u  /* game -> helper */
#define EE_UPSCALER_VALUE_OUTPUT_READY    3u  /* helper -> game */
#define EE_UPSCALER_VALUE_FINISHED        4u  /* game -> helper */

/* Per-frame values for the streaming loop. Frame 0 is 2/3/4; each frame adds
   three to the value so the timeline stays strictly increasing. */
#define EE_UPSCALER_FRAME_INPUT_READY(n)  (2ull + 3ull * (unsigned long long)(n))
#define EE_UPSCALER_FRAME_OUTPUT_READY(n) (3ull + 3ull * (unsigned long long)(n))
#define EE_UPSCALER_FRAME_FINISHED(n)     (4ull + 3ull * (unsigned long long)(n))

enum EEUpscalerFormat {
    EE_UPSCALER_FORMAT_RGBA16F = 1
};

/* Formats of the auxiliary shared textures. */
enum EEUpscalerAuxFormat {
    EE_UPSCALER_AUX_DEPTH_R32F = 1,
    EE_UPSCALER_AUX_MOTION_RG16F = 2
};

/* Per-frame pipe message: the jitter applied to the projection this frame, a
   reset flag on cuts/loads, the depth range, and the camera matrices used to
   build the camera part of the motion field. The done message is the same
   struct with type=EE_UPSCALER_MSG_DONE. */
enum EEUpscalerMessageType {
    EE_UPSCALER_MSG_FRAME = 1,
    EE_UPSCALER_MSG_DONE = 2
};

#pragma pack(push, 1)
struct EEUpscalerMessage {
    uint32_t magic;
    uint32_t version;
    uint32_t type;
    float    jitterX;
    float    jitterY;
    uint32_t reset;
    float    minZ;      /* MinZ_MaxZRatio.z */
    float    maxZ;      /* MinZ_MaxZRatio.w */
    uint32_t hasCamera; /* inverseViewProjection/previousViewProjection are valid */
    uint32_t hasMotion; /* motionSource carries the native velocity buffer */
    uint32_t hasDepth;  /* depthSource carries the engine's true D24S8 depth */
    /* Row-major, row-vector (v * M), the same convention as the engine upload.
       inverseViewProjection is the unjittered current view-projection inverse;
       previousViewProjection is the unjittered previous view-projection. */
    float    inverseViewProjection[16];
    float    previousViewProjection[16];
};
#pragma pack(pop)

#pragma pack(push, 1)
struct EEUpscalerHello {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t gamePid;
    uint32_t motionWidth;   /* native velocity buffer size (0 = scene size) */
    uint32_t motionHeight;
    uint32_t motionFormat;  /* VkFormat of the velocity source (0 = BGRA8) */
};

struct EEUpscalerShared {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t reserved;
    uint64_t inputTextureHandle;   /* valid in the game process */
    uint64_t outputTextureHandle;  /* valid in the game process */
    uint64_t depthTextureHandle;   /* R32_FLOAT */
    uint64_t motionTextureHandle;  /* R16G16_FLOAT */
    uint64_t motionSourceTextureHandle; /* native velocity (BGRA8/RGBA8) */
    uint64_t depthSourceTextureHandle;  /* true engine depth (D24S8) */
    uint64_t fenceHandle;          /* valid in the game process */
    /* D3D12 allocation sizes (GetResourceAllocationInfo). A dedicated import of
       an external allocation must use the size the other API allocated, which
       can differ from Vulkan's own requirement for an identical image. */
    uint64_t inputAllocationSize;
    uint64_t outputAllocationSize;
    uint64_t depthAllocationSize;
    uint64_t motionAllocationSize;
    uint64_t motionSourceAllocationSize;
    uint64_t depthSourceAllocationSize;
    uint64_t luid;                 /* adapter LUID, informational for the probe */
    char     adapterName[128];
};

struct EEUpscalerDone {
    uint32_t magic;
    uint32_t version;
};
#pragma pack(pop)

#endif /* EE_UPSCALER_PROTOCOL_H */
