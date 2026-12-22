// Aurora Shaders - Linux DLSS Frame Generation backend (direct NGX Vulkan).
//
// Uses NVIDIA's native Linux NGX Frame Generation runtime (libnvidia-ngx-dlssg.so) directly
// via Vulkan — no Streamline required. Supports 2x, 3x, 4x, and 6x Multi-Frame Generation on
// compatible RTX GPUs, with HUD-less input and a dedicated paced Vulkan display thread on a
// Wayland subsurface (or X11 child window) so Hytale's OpenGL render thread never stalls.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "nvsdk_ngx_defs.h"
#include "nvsdk_ngx_defs_vk.h"
#include "nvsdk_ngx_defs_dlssg.h"
#include "aud_framegen.h"

// ----------------------------------------------------------------------------------------
// Minimal Wayland / X11 / Vulkan WSI ABI definitions (loaded dynamically via dlopen)

#define VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME "VK_KHR_wayland_surface"
#define VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR ((VkStructureType)1000006000)
typedef struct VkWaylandSurfaceCreateInfoKHR {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    void *display;
    void *surface;
} VkWaylandSurfaceCreateInfoKHR;
typedef VkResult (*PFN_vkCreateWaylandSurfaceKHR)(VkInstance, const VkWaylandSurfaceCreateInfoKHR *, const VkAllocationCallbacks *, VkSurfaceKHR *);

#define VK_KHR_XLIB_SURFACE_EXTENSION_NAME "VK_KHR_xlib_surface"
#define VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR ((VkStructureType)1000004000)
typedef struct VkXlibSurfaceCreateInfoKHR {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    void *dpy;
    unsigned long window;
} VkXlibSurfaceCreateInfoKHR;
typedef VkResult (*PFN_vkCreateXlibSurfaceKHR)(VkInstance, const VkXlibSurfaceCreateInfoKHR *, const VkAllocationCallbacks *, VkSurfaceKHR *);

// Wayland core opcodes (verified against wayland-client-protocol.h)
#define WL_DISPLAY_GET_REGISTRY        1
#define WL_REGISTRY_BIND               0
#define WL_COMPOSITOR_CREATE_SURFACE   0
#define WL_COMPOSITOR_CREATE_REGION    1
#define WL_SURFACE_DESTROY             0
#define WL_SURFACE_ATTACH              1
#define WL_SURFACE_SET_INPUT_REGION    5
#define WL_SURFACE_COMMIT              6
#define WL_SURFACE_SET_BUFFER_SCALE    8
#define WL_REGION_DESTROY              0
#define WL_SUBCOMPOSITOR_GET_SUBSURFACE 1
#define WL_SUBSURFACE_DESTROY          0
#define WL_SUBSURFACE_SET_POSITION     1
#define WL_SUBSURFACE_PLACE_ABOVE      2
#define WL_SUBSURFACE_SET_DESYNC       5
#define WL_MARSHAL_FLAG_DESTROY        (1u << 0)

typedef void *(*PFN_wl_proxy_marshal_flags)(void *proxy, uint32_t opcode, const void *interface, uint32_t version, uint32_t flags, ...);
typedef int (*PFN_wl_proxy_add_listener)(void *proxy, void (**impl)(void), void *data);
typedef void (*PFN_wl_proxy_destroy)(void *proxy);
typedef uint32_t (*PFN_wl_proxy_get_version)(void *proxy);
typedef void (*PFN_wl_proxy_set_queue)(void *proxy, void *queue);
typedef void *(*PFN_wl_display_create_queue)(void *display);
typedef void (*PFN_wl_event_queue_destroy)(void *queue);
typedef int (*PFN_wl_display_roundtrip_queue)(void *display, void *queue);
typedef int (*PFN_wl_display_flush)(void *display);

typedef struct {
    void (*global)(void *data, void *registry, uint32_t name, const char *interface, uint32_t version);
    void (*global_remove)(void *data, void *registry, uint32_t name);
} WlRegistryListener;

// ----------------------------------------------------------------------------------------
// GL types & entry points

typedef unsigned int GLuint, GLenum, GLbitfield;
typedef int GLint, GLsizei;
typedef float GLfloat;
typedef unsigned char GLboolean;
typedef unsigned long long GLuint64;
#define GL_TEXTURE_2D 0x0de1
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_NEAREST 0x2600
#define GL_RGBA8 0x8058
#define GL_RGBA16F 0x881a
#define GL_R32F 0x822e
#define GL_RG16F 0x822f
#define GL_BLEND 0x0be2
#define GL_DEPTH_TEST 0x0b71
#define GL_SCISSOR_TEST 0x0c11
#define GL_CULL_FACE 0x0b44
#define GL_STENCIL_TEST 0x0b90
#define GL_VIEWPORT 0x0ba2
#define GL_TRIANGLES 0x0004
#define GL_READ_BUFFER 0x0c02
#define GL_BACK 0x0405
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_HANDLE_TYPE_OPAQUE_FD_EXT 0x9586
#define GL_DEDICATED_MEMORY_OBJECT_EXT 0x9581
#define GL_LAYOUT_GENERAL_EXT 0x958d
#define GL_DEVICE_UUID_EXT 0x9597

#define AFG_GL_FUNCS(X) \
    X(void, CreateMemoryObjectsEXT, (GLsizei, GLuint *)) \
    X(void, DeleteMemoryObjectsEXT, (GLsizei, const GLuint *)) \
    X(void, MemoryObjectParameterivEXT, (GLuint, GLenum, const GLint *)) \
    X(void, ImportMemoryFdEXT, (GLuint, GLuint64, GLenum, int)) \
    X(void, TexStorageMem2DEXT, (GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, GLuint64)) \
    X(void, GenSemaphoresEXT, (GLsizei, GLuint *)) \
    X(void, DeleteSemaphoresEXT, (GLsizei, const GLuint *)) \
    X(void, ImportSemaphoreFdEXT, (GLuint, GLenum, int)) \
    X(void, SignalSemaphoreEXT, (GLuint, GLuint, const GLuint *, GLuint, const GLuint *, const GLenum *)) \
    X(void, WaitSemaphoreEXT, (GLuint, GLuint, const GLuint *, GLuint, const GLuint *, const GLenum *)) \
    X(void, GetUnsignedBytei_vEXT, (GLenum, GLuint, unsigned char *)) \
    X(void, GenTextures, (GLsizei, GLuint *)) \
    X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, BindSampler, (GLuint, GLuint)) \
    X(void, GenFramebuffers, (GLsizei, GLuint *)) \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint *)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(void, DrawBuffers, (GLsizei, const GLenum *)) \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, ReadBuffer, (GLenum)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const char *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, UseProgram, (GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const char *)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) \
    X(void, DeleteVertexArrays, (GLsizei, const GLuint *)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, GetIntegerv, (GLenum, GLint *)) \
    X(void, GetIntegeri_v, (GLenum, GLuint, GLint *)) \
    X(GLboolean, IsEnabled, (GLenum)) \
    X(void, Enable, (GLenum)) \
    X(void, Disable, (GLenum)) \
    X(void, Flush, (void)) \
    X(void, Finish, (void))

#define AFG_GL_DECL(ret, name, args) static ret (*afg_gl##name) args;
AFG_GL_FUNCS(AFG_GL_DECL)

// ----------------------------------------------------------------------------------------
// Vulkan & NGX entry points

#define AFG_VK_FUNCS(X) \
    X(vkCreateInstance) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) \
    X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) \
    X(vkQueueSubmit) X(vkQueueWaitIdle) \
    X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkDestroyFence) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkWaitSemaphores) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) \
    X(vkCreateImageView) X(vkDestroyImageView) \
    X(vkGetMemoryFdKHR) X(vkGetSemaphoreFdKHR) \
    X(vkCmdPipelineBarrier) X(vkCmdBlitImage) X(vkCmdCopyImage) \
    X(vkSetLatencySleepModeNV) X(vkLatencySleepNV) X(vkSetLatencyMarkerNV)

#define AFG_VK_DECL(n) static PFN_##n afg_##n;
AFG_VK_FUNCS(AFG_VK_DECL)
static PFN_vkGetInstanceProcAddr afg_vkGetInstanceProcAddr;
static PFN_vkCreateWaylandSurfaceKHR afg_vkCreateWaylandSurfaceKHR;
static PFN_vkCreateXlibSurfaceKHR afg_vkCreateXlibSurfaceKHR;

typedef NVSDK_NGX_Result (*PFN_FG_NGX_RequiredExtensions)(unsigned int *, const char ***, unsigned int *, const char ***);
typedef NVSDK_NGX_Result (*PFN_FG_NGX_Init_ProjectID_Ext)(const char *, NVSDK_NGX_EngineType, const char *, const wchar_t *,
                                                          VkInstance, VkPhysicalDevice, VkDevice, PFN_vkGetInstanceProcAddr,
                                                          PFN_vkGetDeviceProcAddr, NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo *);
typedef void (*PFN_FG_NGX_Shutdown1)(VkDevice, NVSDK_NGX_Result *);
typedef NVSDK_NGX_Result (*PFN_FG_NGX_GetParams)(NVSDK_NGX_Parameter **);
typedef NVSDK_NGX_Result (*PFN_FG_NGX_DestroyParameters)(NVSDK_NGX_Parameter *);
typedef NVSDK_NGX_Result (*PFN_FG_NGX_CreateFeature1)(VkDevice, VkCommandBuffer, NVSDK_NGX_Feature, NVSDK_NGX_Parameter *, NVSDK_NGX_Handle **);
typedef NVSDK_NGX_Result (*PFN_FG_NGX_EvaluateFeature)(VkCommandBuffer, const NVSDK_NGX_Handle *, const NVSDK_NGX_Parameter *, void *);
typedef NVSDK_NGX_Result (*PFN_FG_NGX_ReleaseFeature)(NVSDK_NGX_Handle *);

static PFN_FG_NGX_RequiredExtensions fg_ngxRequiredExtensions;
static PFN_FG_NGX_Init_ProjectID_Ext fg_ngxInit;
static PFN_FG_NGX_Shutdown1 fg_ngxShutdown1;
static PFN_FG_NGX_GetParams fg_ngxGetCapabilityParameters, fg_ngxAllocateParameters;
static PFN_FG_NGX_DestroyParameters fg_ngxDestroyParameters;
static PFN_FG_NGX_CreateFeature1 fg_ngxCreateFeature1;
static PFN_FG_NGX_EvaluateFeature fg_ngxEvaluateFeature;
static PFN_FG_NGX_ReleaseFeature fg_ngxReleaseFeature;

// Linux C++ ABI vtable for NVSDK_NGX_Parameter (declaration order in nvsdk_ngx_params.h)
#define FG_NGX_VT(p) (*(void ***)(p))
static void fg_ngx_set_ull(NVSDK_NGX_Parameter *p, const char *n, unsigned long long v) { ((void (*)(void *, const char *, unsigned long long))FG_NGX_VT(p)[0])(p, n, v); }
static void fg_ngx_set_f(NVSDK_NGX_Parameter *p, const char *n, float v) { ((void (*)(void *, const char *, float))FG_NGX_VT(p)[1])(p, n, v); }
static void fg_ngx_set_ui(NVSDK_NGX_Parameter *p, const char *n, unsigned v) { ((void (*)(void *, const char *, unsigned))FG_NGX_VT(p)[3])(p, n, v); }
static void fg_ngx_set_i(NVSDK_NGX_Parameter *p, const char *n, int v) { ((void (*)(void *, const char *, int))FG_NGX_VT(p)[4])(p, n, v); }
static void fg_ngx_set_ptr(NVSDK_NGX_Parameter *p, const char *n, void *v) { ((void (*)(void *, const char *, void *))FG_NGX_VT(p)[7])(p, n, v); }
static NVSDK_NGX_Result fg_ngx_get_ui(NVSDK_NGX_Parameter *p, const char *n, unsigned *v) { return ((NVSDK_NGX_Result (*)(void *, const char *, unsigned *))FG_NGX_VT(p)[11])(p, n, v); }
static NVSDK_NGX_Result fg_ngx_get_i(NVSDK_NGX_Parameter *p, const char *n, int *v) { return ((NVSDK_NGX_Result (*)(void *, const char *, int *))FG_NGX_VT(p)[12])(p, n, v); }

// ----------------------------------------------------------------------------------------
// State

#define FG_MAX_GENERATED 5   // up to 6x (5 generated + 1 real)
#define FG_SETS 2
#define FG_MAX_SWAP_IMAGES 8
#define FG_FENCE_TIMEOUT 2000000000ULL   // a failed submission must not hang the display thread

enum {
    FG_IMG_COLOR,
    FG_IMG_DEPTH,
    FG_IMG_MOTION,
    FG_IMG_BACKBUFFER,
    FG_IMG_HUDLESS,
    FG_IMG_BACKBUFFER_TOP,
    FG_IMG_HUDLESS_TOP,
    FG_IMG_COUNT
};

typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkFormat format;
    int width, height;
    GLuint texture, memoryObject;
} FgImage;

typedef struct {
    FgImage interp[FG_MAX_GENERATED];
    FgImage real;
    VkCommandBuffer evalCmd;
    VkFence evalFence;
    VkSemaphore readySem;
    int count;          // generated frames in this set (0..FG_MAX_GENERATED)
    int busy;           // 1 while queued or being displayed by display thread
    int64_t frameNs;    // smoothed game frame interval for pacing
    int64_t submitNs;   // monotonic timestamp of submission
    uint64_t reflexId;  // VK_NV_low_latency2 presentID for this game frame
} FgSet;

static AfgLog fg_logger;
#define FG_LOG(...) do { if (fg_logger) fg_logger(__VA_ARGS__); } while (0)

static char fg_statusText[160] = "Off";
static unsigned fg_presentedFrames;
static unsigned fg_maxGenerated = 1;
static int fg_initialized, fg_ready, fg_ngxReady;
static int fg_inputsCaptured, fg_hudCaptured, fg_vkPending;
static int fg_renderW, fg_renderH, fg_outputW, fg_outputH;
static uint64_t fg_sequence;
static int64_t fg_lastSubmitNs, fg_smoothFrameNs;

static void *fg_vkLib, *fg_ngxLib, *fg_sdlWindow;
static VkInstance fg_instance;
static VkPhysicalDevice fg_phys;
static VkDevice fg_device;
static VkQueue fg_queue, fg_presentQueue;
static uint32_t fg_queueFamily = UINT32_MAX;
static int fg_sharedQueue;
static pthread_mutex_t fg_queueMu = PTHREAD_MUTEX_INITIALIZER;
static VkPhysicalDeviceMemoryProperties fg_memProps;

static VkSurfaceKHR fg_surface;
static VkSwapchainKHR fg_swapchain;
static VkFormat fg_swapFormat;
static uint32_t fg_swapCount;
static VkImage fg_swapImages[FG_MAX_SWAP_IMAGES];
static VkSemaphore fg_presentSems[FG_MAX_SWAP_IMAGES];
static VkSemaphore fg_acquireSem;
static VkSemaphore fg_reflexSem;
static int fg_reflexReady;
static uint64_t fg_reflexId;

static VkCommandPool fg_evalPool, fg_dispPool;
static VkCommandBuffer fg_dispCmd;
static VkFence fg_dispFence;
static VkSemaphore fg_glReady, fg_vkReady;
static GLuint fg_glReadyName, fg_vkReadyName;
static GLuint fg_convProg, fg_convVao, fg_copyFbo, fg_inputFbo;

static FgImage fg_images[FG_IMG_COUNT];
static GLuint fg_rawTex[3]; // Pure GL staging textures for AFG_COLOR/DEPTH/MOTION when DLSS SR is off (avoids read-write feedback loop)
static FgSet fg_sets[FG_SETS];
static NVSDK_NGX_Parameter *fg_params;
static NVSDK_NGX_Handle *fg_feature;
static int fg_featW, fg_featH, fg_featRW, fg_featRH;
static VkFormat fg_featFmt;

// Display thread state
static pthread_t fg_dispThread;
static int fg_dispThreadRunning;
static pthread_mutex_t fg_dispMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fg_dispCv = PTHREAD_COND_INITIALIZER;
static int fg_dispQueue[FG_SETS];
static int fg_dispHead, fg_dispTail, fg_dispCount, fg_dispStop, fg_dispSwapLost;

// Wayland subsurface state
static void *fg_wlLib;
static void *fg_wlDisplay, *fg_wlParentSurface, *fg_wlCompositor, *fg_wlSubcompositor;
static void *fg_wlSurface, *fg_wlSubsurface;
static PFN_wl_proxy_marshal_flags fg_wl_marshal_flags;
static PFN_wl_proxy_add_listener fg_wl_add_listener;
static PFN_wl_proxy_destroy fg_wl_proxy_destroy;
static PFN_wl_proxy_get_version fg_wl_get_version;
static PFN_wl_proxy_set_queue fg_wl_set_queue;
static PFN_wl_display_create_queue fg_wl_create_queue;
static PFN_wl_event_queue_destroy fg_wl_destroy_queue;
static PFN_wl_display_roundtrip_queue fg_wl_roundtrip_queue;
static PFN_wl_display_flush fg_wl_flush;
static const void *fg_wl_registry_iface, *fg_wl_compositor_iface, *fg_wl_subcompositor_iface;
static const void *fg_wl_surface_iface, *fg_wl_subsurface_iface, *fg_wl_region_iface;

// X11 child window fallback state
static void *fg_x11Lib;
static void *fg_x11Display;
static unsigned long fg_x11Parent, fg_x11Child;
static int fg_backend; // 1 = Wayland, 2 = X11

// SDL3 dynamic helpers
static uint32_t (*fg_sdl_get_props)(void *);
static void *(*fg_sdl_get_ptr_prop)(uint32_t, const char *, void *);
static int64_t (*fg_sdl_get_num_prop)(uint32_t, const char *, int64_t);
static uint64_t (*fg_sdl_get_flags)(void *);
static bool (*fg_sdl_get_size)(void *, int *, int *);

static int64_t fg_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int fg_vk_ok(VkResult r, const char *op)
{
    if (r == VK_SUCCESS) return 1;
    snprintf(fg_statusText, sizeof(fg_statusText), "%s failed (%d)", op, (int)r);
    FG_LOG("framegen: %s", fg_statusText);
    return 0;
}

static void fg_ngx_log(const char *msg, NVSDK_NGX_Logging_Level level, NVSDK_NGX_Feature feat)
{
    (void)level; (void)feat;
    if (!msg || !msg[0]) return;
    size_t n = strlen(msg);
    while (n > 0 && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) n--;
    if (n > 0) FG_LOG("ngx-fg: %.*s", (int)n, msg);
}

// ----------------------------------------------------------------------------------------
// Wayland subsurface / X11 child window management

static void wl_on_global(void *data, void *registry, uint32_t name, const char *iface, uint32_t version)
{
    (void)data;
    if (!strcmp(iface, "wl_compositor") && !fg_wlCompositor) {
        uint32_t v = version < 4 ? version : 4;
        fg_wlCompositor = fg_wl_marshal_flags(registry, WL_REGISTRY_BIND, fg_wl_compositor_iface, v, 0, name, iface, v, NULL);
    } else if (!strcmp(iface, "wl_subcompositor") && !fg_wlSubcompositor) {
        fg_wlSubcompositor = fg_wl_marshal_flags(registry, WL_REGISTRY_BIND, fg_wl_subcompositor_iface, 1, 0, name, iface, 1, NULL);
    }
}

static void wl_on_global_remove(void *data, void *registry, uint32_t name) { (void)data; (void)registry; (void)name; }

static int fg_wayland_init(void *wlDisplay, void *wlParentSurface)
{
    fg_wlLib = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!fg_wlLib) { FG_LOG("framegen: libwayland-client.so.0 not found"); return 0; }
#define WL_SYM(var, name) var = dlsym(fg_wlLib, name); if (!var) { FG_LOG("framegen: missing Wayland symbol %s", name); return 0; }
    WL_SYM(fg_wl_marshal_flags, "wl_proxy_marshal_flags")
    WL_SYM(fg_wl_add_listener, "wl_proxy_add_listener")
    WL_SYM(fg_wl_proxy_destroy, "wl_proxy_destroy")
    WL_SYM(fg_wl_get_version, "wl_proxy_get_version")
    WL_SYM(fg_wl_set_queue, "wl_proxy_set_queue")
    WL_SYM(fg_wl_create_queue, "wl_display_create_queue")
    WL_SYM(fg_wl_destroy_queue, "wl_event_queue_destroy")
    WL_SYM(fg_wl_roundtrip_queue, "wl_display_roundtrip_queue")
    WL_SYM(fg_wl_flush, "wl_display_flush")
    WL_SYM(fg_wl_registry_iface, "wl_registry_interface")
    WL_SYM(fg_wl_compositor_iface, "wl_compositor_interface")
    WL_SYM(fg_wl_subcompositor_iface, "wl_subcompositor_interface")
    WL_SYM(fg_wl_surface_iface, "wl_surface_interface")
    WL_SYM(fg_wl_subsurface_iface, "wl_subsurface_interface")
    WL_SYM(fg_wl_region_iface, "wl_region_interface")
#undef WL_SYM

    fg_wlDisplay = wlDisplay;
    fg_wlParentSurface = wlParentSurface;

    void *queue = fg_wl_create_queue(wlDisplay);
    if (!queue) return 0;
    void *registry = fg_wl_marshal_flags(wlDisplay, WL_DISPLAY_GET_REGISTRY, fg_wl_registry_iface, 1, 0, NULL);
    if (!registry) { fg_wl_destroy_queue(queue); return 0; }
    fg_wl_set_queue(registry, queue);
    static const WlRegistryListener listener = {wl_on_global, wl_on_global_remove};
    fg_wl_add_listener(registry, (void (**)(void))&listener, NULL);
    fg_wl_roundtrip_queue(wlDisplay, queue);
    // Detach bound globals from the temporary queue before destroying it.
    if (fg_wlCompositor) fg_wl_set_queue(fg_wlCompositor, NULL);
    if (fg_wlSubcompositor) fg_wl_set_queue(fg_wlSubcompositor, NULL);
    fg_wl_proxy_destroy(registry);
    fg_wl_destroy_queue(queue);

    if (!fg_wlCompositor || !fg_wlSubcompositor) {
        FG_LOG("framegen: Wayland compositor or subcompositor unavailable");
        return 0;
    }

    uint32_t compVer = fg_wl_get_version(fg_wlCompositor);
    fg_wlSurface = fg_wl_marshal_flags(fg_wlCompositor, WL_COMPOSITOR_CREATE_SURFACE, fg_wl_surface_iface, compVer, 0, NULL);
    if (!fg_wlSurface) return 0;

    // Empty input region so mouse/keyboard events pass straight through to Hytale.
    void *emptyRegion = fg_wl_marshal_flags(fg_wlCompositor, WL_COMPOSITOR_CREATE_REGION, fg_wl_region_iface, compVer, 0, NULL);
    if (emptyRegion) {
        fg_wl_marshal_flags(fg_wlSurface, WL_SURFACE_SET_INPUT_REGION, NULL, compVer, 0, emptyRegion);
        fg_wl_marshal_flags(emptyRegion, WL_REGION_DESTROY, NULL, fg_wl_get_version(emptyRegion), WL_MARSHAL_FLAG_DESTROY);
    }

    fg_wlSubsurface = fg_wl_marshal_flags(fg_wlSubcompositor, WL_SUBCOMPOSITOR_GET_SUBSURFACE, fg_wl_subsurface_iface, 1, 0,
                                          NULL, fg_wlSurface, fg_wlParentSurface);
    if (!fg_wlSubsurface) return 0;
    fg_wl_marshal_flags(fg_wlSubsurface, WL_SUBSURFACE_SET_POSITION, NULL, 1, 0, 0, 0);
    fg_wl_marshal_flags(fg_wlSubsurface, WL_SUBSURFACE_PLACE_ABOVE, NULL, 1, 0, fg_wlParentSurface);
    fg_wl_marshal_flags(fg_wlSubsurface, WL_SUBSURFACE_SET_DESYNC, NULL, 1, 0);
    fg_wl_marshal_flags(fg_wlSurface, WL_SURFACE_COMMIT, NULL, compVer, 0);
    fg_wl_marshal_flags(fg_wlParentSurface, WL_SURFACE_COMMIT, NULL, fg_wl_get_version(fg_wlParentSurface), 0);
    fg_wl_flush(fg_wlDisplay);

    fg_backend = 1;
    FG_LOG("framegen: Wayland subsurface presentation overlay created");
    return 1;
}

static void fg_wayland_update_scale(int pixelW)
{
    if (fg_backend != 1 || !fg_wlSurface || !fg_sdl_get_size || !fg_sdlWindow) return;
    int lw = 0, lh = 0;
    if (!fg_sdl_get_size(fg_sdlWindow, &lw, &lh) || lw <= 0) return;
    int scale = (pixelW >= lw && pixelW % lw == 0) ? (pixelW / lw) : 1;
    uint32_t ver = fg_wl_get_version(fg_wlSurface);
    if (ver >= 3) fg_wl_marshal_flags(fg_wlSurface, WL_SURFACE_SET_BUFFER_SCALE, NULL, ver, 0, scale);
}

static void fg_wayland_hide(void)
{
    if (fg_backend != 1 || !fg_wlSurface || !fg_wlDisplay) return;
    uint32_t ver = fg_wl_get_version(fg_wlSurface);
    fg_wl_marshal_flags(fg_wlSurface, WL_SURFACE_ATTACH, NULL, ver, 0, NULL, 0, 0);
    fg_wl_marshal_flags(fg_wlSurface, WL_SURFACE_COMMIT, NULL, ver, 0);
    fg_wl_flush(fg_wlDisplay);
}

static void fg_wayland_shutdown(void)
{
    if (fg_wlSubsurface) {
        fg_wl_marshal_flags(fg_wlSubsurface, WL_SUBSURFACE_DESTROY, NULL, 1, WL_MARSHAL_FLAG_DESTROY);
        fg_wlSubsurface = NULL;
    }
    if (fg_wlSurface) {
        fg_wl_marshal_flags(fg_wlSurface, WL_SURFACE_DESTROY, NULL, fg_wl_get_version(fg_wlSurface), WL_MARSHAL_FLAG_DESTROY);
        fg_wlSurface = NULL;
    }
    if (fg_wlSubcompositor) { fg_wl_proxy_destroy(fg_wlSubcompositor); fg_wlSubcompositor = NULL; }
    if (fg_wlCompositor) { fg_wl_proxy_destroy(fg_wlCompositor); fg_wlCompositor = NULL; }
    if (fg_wlDisplay && fg_wl_flush) fg_wl_flush(fg_wlDisplay);
    fg_wlDisplay = fg_wlParentSurface = NULL;
    if (fg_wlLib) { dlclose(fg_wlLib); fg_wlLib = NULL; }
}

static int fg_x11_init(void *dpy, unsigned long parent)
{
    fg_x11Lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!fg_x11Lib) return 0;
    unsigned long (*createSimple)(void *, unsigned long, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long) =
        dlsym(fg_x11Lib, "XCreateSimpleWindow");
    int (*mapWin)(void *, unsigned long) = dlsym(fg_x11Lib, "XMapWindow");
    int (*flush)(void *) = dlsym(fg_x11Lib, "XFlush");
    if (!createSimple || !mapWin || !flush) return 0;
    fg_x11Display = dpy;
    fg_x11Parent = parent;
    fg_x11Child = createSimple(dpy, parent, 0, 0, 64, 64, 0, 0, 0);
    if (!fg_x11Child) return 0;
    // Best-effort input pass-through via libXext XShapeCombineRectangles(ShapeInput).
    void *xext = dlopen("libXext.so.6", RTLD_NOW | RTLD_LOCAL);
    if (xext) {
        void (*shapeRects)(void *, unsigned long, int, int, int, void *, int, int, int) = dlsym(xext, "XShapeCombineRectangles");
        if (shapeRects) shapeRects(dpy, fg_x11Child, 2 /* ShapeInput */, 0, 0, NULL, 0, 0 /* ShapeSet */, 0);
        dlclose(xext);
    }
    mapWin(dpy, fg_x11Child);
    flush(dpy);
    fg_backend = 2;
    FG_LOG("framegen: X11 child presentation window created");
    return 1;
}

static void fg_x11_resize(int w, int h, int map)
{
    if (fg_backend != 2 || !fg_x11Lib || !fg_x11Display || !fg_x11Child) return;
    int (*resizeWin)(void *, unsigned long, unsigned, unsigned) = dlsym(fg_x11Lib, "XResizeWindow");
    int (*mapWin)(void *, unsigned long) = dlsym(fg_x11Lib, map ? "XMapWindow" : "XUnmapWindow");
    int (*flush)(void *) = dlsym(fg_x11Lib, "XFlush");
    if (map && resizeWin && w > 0 && h > 0) resizeWin(fg_x11Display, fg_x11Child, (unsigned)w, (unsigned)h);
    if (mapWin) mapWin(fg_x11Display, fg_x11Child);
    if (flush) flush(fg_x11Display);
}

static void fg_x11_shutdown(void)
{
    if (fg_x11Lib && fg_x11Display && fg_x11Child) {
        int (*destroyWin)(void *, unsigned long) = dlsym(fg_x11Lib, "XDestroyWindow");
        int (*flush)(void *) = dlsym(fg_x11Lib, "XFlush");
        if (destroyWin) destroyWin(fg_x11Display, fg_x11Child);
        if (flush) flush(fg_x11Display);
    }
    fg_x11Child = fg_x11Parent = 0;
    fg_x11Display = NULL;
    if (fg_x11Lib) { dlclose(fg_x11Lib); fg_x11Lib = NULL; }
}

// ----------------------------------------------------------------------------------------
// Vulkan image & semaphore helpers

static void fg_destroy_image(FgImage *im)
{
    if (im->texture) afg_glDeleteTextures(1, &im->texture);
    if (im->memoryObject) afg_glDeleteMemoryObjectsEXT(1, &im->memoryObject);
    if (im->view) afg_vkDestroyImageView(fg_device, im->view, NULL);
    if (im->image) afg_vkDestroyImage(fg_device, im->image, NULL);
    if (im->memory) afg_vkFreeMemory(fg_device, im->memory, NULL);
    memset(im, 0, sizeof(*im));
}

static int fg_create_image(FgImage *im, int width, int height, VkFormat vkFmt, GLenum glFmt)
{
    memset(im, 0, sizeof(*im));
    im->format = vkFmt; im->width = width; im->height = height;
    VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, glFmt ? (void *)&ext : NULL};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = vkFmt;
    ici.extent.width = (uint32_t)width;
    ici.extent.height = (uint32_t)height;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!fg_vk_ok(afg_vkCreateImage(fg_device, &ici, NULL, &im->image), "create FG image")) return 0;

    VkMemoryRequirements req;
    afg_vkGetImageMemoryRequirements(fg_device, im->image, &req);
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = im->image;
    VkExportMemoryAllocateInfo exp = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded};
    exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, glFmt ? (void *)&exp : (void *)&ded};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = UINT32_MAX;
    for (uint32_t i = 0; i < fg_memProps.memoryTypeCount; i++) {
        if ((req.memoryTypeBits & (1u << i)) && (fg_memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            mai.memoryTypeIndex = i;
            break;
        }
    }
    if (mai.memoryTypeIndex == UINT32_MAX || !fg_vk_ok(afg_vkAllocateMemory(fg_device, &mai, NULL, &im->memory), "allocate FG memory"))
        return 0;
    if (!fg_vk_ok(afg_vkBindImageMemory(fg_device, im->image, im->memory, 0), "bind FG memory")) return 0;

    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = im->image; vci.viewType = VK_IMAGE_VIEW_TYPE_2D; vci.format = vkFmt;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1; vci.subresourceRange.layerCount = 1;
    if (!fg_vk_ok(afg_vkCreateImageView(fg_device, &vci, NULL, &im->view), "create FG image view")) return 0;

    if (glFmt) {
        VkMemoryGetFdInfoKHR fdi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
        fdi.memory = im->memory; fdi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        int fd = -1;
        if (!fg_vk_ok(afg_vkGetMemoryFdKHR(fg_device, &fdi, &fd), "export FG image fd") || fd < 0) return 0;
        afg_glCreateMemoryObjectsEXT(1, &im->memoryObject);
        GLint dedicated = 1;
        afg_glMemoryObjectParameterivEXT(im->memoryObject, GL_DEDICATED_MEMORY_OBJECT_EXT, &dedicated);
        afg_glImportMemoryFdEXT(im->memoryObject, req.size, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);
        // GL owns fd on success of glImportMemoryFdEXT.
        GLint prevTex = 0;
        afg_glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
        afg_glGenTextures(1, &im->texture);
        afg_glBindTexture(GL_TEXTURE_2D, im->texture);
        afg_glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, glFmt, width, height, im->memoryObject, 0);
        afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812f);
        afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812f);
        afg_glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
    }
    return 1;
}

static int fg_shared_semaphore(VkSemaphore *sem, GLuint *glName)
{
    VkExportSemaphoreCreateInfo exp = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    exp.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &exp};
    if (!fg_vk_ok(afg_vkCreateSemaphore(fg_device, &sci, NULL, sem), "create FG semaphore")) return 0;
    VkSemaphoreGetFdInfoKHR fdi = {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
    fdi.semaphore = *sem; fdi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    int fd = -1;
    if (!fg_vk_ok(afg_vkGetSemaphoreFdKHR(fg_device, &fdi, &fd), "export FG semaphore fd") || fd < 0) return 0;
    afg_glGenSemaphoresEXT(1, glName);
    afg_glImportSemaphoreFdEXT(*glName, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);
    return 1;
}

static void fg_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout oldL, VkImageLayout newL, uint32_t srcQ, uint32_t dstQ)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = oldL; b.newLayout = newL;
    b.srcQueueFamilyIndex = srcQ; b.dstQueueFamilyIndex = dstQ;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1; b.subresourceRange.layerCount = 1;
    afg_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

static void fg_flip_blit(VkCommandBuffer cb, VkImage src, VkImage dst, int w, int h)
{
    VkImageBlit r = {0};
    r.srcSubresource.aspectMask = r.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.srcSubresource.layerCount = r.dstSubresource.layerCount = 1;
    r.srcOffsets[0].x = 0; r.srcOffsets[0].y = h; r.srcOffsets[0].z = 0;
    r.srcOffsets[1].x = w; r.srcOffsets[1].y = 0; r.srcOffsets[1].z = 1;
    r.dstOffsets[0].x = 0; r.dstOffsets[0].y = 0; r.dstOffsets[0].z = 0;
    r.dstOffsets[1].x = w; r.dstOffsets[1].y = h; r.dstOffsets[1].z = 1;
    afg_vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
}

static void fg_copy_img(VkCommandBuffer cb, VkImage src, VkImage dst, int w, int h)
{
    VkImageCopy c = {0};
    c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
    c.extent.width = (uint32_t)w; c.extent.height = (uint32_t)h; c.extent.depth = 1;
    afg_vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
}

static NVSDK_NGX_Resource_VK fg_ngx_res(const FgImage *im, bool readWrite)
{
    NVSDK_NGX_Resource_VK res;
    memset(&res, 0, sizeof(res));
    res.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW;
    res.ReadWrite = readWrite;
    res.Resource.ImageViewInfo.ImageView = im->view;
    res.Resource.ImageViewInfo.Image = im->image;
    res.Resource.ImageViewInfo.SubresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    res.Resource.ImageViewInfo.SubresourceRange.levelCount = 1;
    res.Resource.ImageViewInfo.SubresourceRange.layerCount = 1;
    res.Resource.ImageViewInfo.Format = im->format;
    res.Resource.ImageViewInfo.Width = (unsigned)im->width;
    res.Resource.ImageViewInfo.Height = (unsigned)im->height;
    return res;
}

static int fg_create_conversion(void)
{
    const char *sources[2] = {
        "#version 410 core\nout vec2 uv;void main(){vec2 pos=vec2((gl_VertexID<<1)&2,gl_VertexID&2);uv=pos;gl_Position=vec4(pos*2-1,0,1);}",
        "#version 410 core\nin vec2 uv;layout(location=0)out float depth;layout(location=1)out vec2 motion;"
        "uniform sampler2D depthInput,motionInput;uniform bool linearDepth;uniform vec2 projectionDepth;"
        "void main(){vec2 coord=vec2(uv.x,1-uv.y);float value=texture(depthInput,coord).r;"
        "depth=linearDepth?clamp((-projectionDepth.x+projectionDepth.y/max(value,0.00001))*0.5+0.5,0,1):value;"
        "motion=texture(motionInput,coord).rg*vec2(1,-1);}"
    };
    fg_convProg = afg_glCreateProgram();
    for (int i = 0; i < 2; i++) {
        GLuint s = afg_glCreateShader(i ? 0x8b30 : 0x8b31);
        afg_glShaderSource(s, 1, &sources[i], NULL);
        afg_glCompileShader(s);
        afg_glAttachShader(fg_convProg, s);
        afg_glDeleteShader(s);
    }
    afg_glLinkProgram(fg_convProg);
    GLint linked = 0;
    afg_glGetProgramiv(fg_convProg, 0x8b82, &linked);
    afg_glGenVertexArrays(1, &fg_convVao);
    afg_glGenFramebuffers(1, &fg_copyFbo);
    afg_glGenFramebuffers(1, &fg_inputFbo);
    return linked != 0;
}

// ----------------------------------------------------------------------------------------
// Dedicated paced Vulkan display thread

static void fg_reflex_marker(uint64_t presentId, VkLatencyMarkerNV marker)
{
    if (!fg_reflexReady || !fg_swapchain || !presentId || !afg_vkSetLatencyMarkerNV) return;
    VkSetLatencyMarkerInfoNV info = {VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV};
    info.presentID = presentId;
    info.marker = marker;
    afg_vkSetLatencyMarkerNV(fg_device, fg_swapchain, &info);
}

static void fg_reflex_sleep(uint64_t presentId)
{
    if (!fg_reflexReady || !fg_swapchain || !fg_reflexSem || !afg_vkLatencySleepNV || !afg_vkWaitSemaphores) return;
    VkLatencySleepInfoNV sleepInfo = {VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV};
    sleepInfo.signalSemaphore = fg_reflexSem;
    sleepInfo.value = presentId;
    if (afg_vkLatencySleepNV(fg_device, fg_swapchain, &sleepInfo) == VK_SUCCESS) {
        VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wi.semaphoreCount = 1;
        wi.pSemaphores = &fg_reflexSem;
        wi.pValues = &presentId;
        afg_vkWaitSemaphores(fg_device, &wi, 50000000ULL);
    }
}

static int fg_present_one(VkImage srcImage, VkSemaphore waitEvalSem, uint64_t reflexId, int isReal)
{
    // The previous copy must finish first: until then the acquire semaphore still has a pending wait.
    if (afg_vkWaitForFences(fg_device, 1, &fg_dispFence, VK_TRUE, FG_FENCE_TIMEOUT) != VK_SUCCESS) { fg_dispSwapLost = 1; return 0; }
    uint32_t imgIdx = 0;
    VkResult acq = afg_vkAcquireNextImageKHR(fg_device, fg_swapchain, 500000000ULL, fg_acquireSem, VK_NULL_HANDLE, &imgIdx);
    if (acq == VK_ERROR_OUT_OF_DATE_KHR) { fg_dispSwapLost = 1; return 0; }
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) { fg_dispSwapLost = 1; return 0; }

    afg_vkResetFences(fg_device, 1, &fg_dispFence);
    afg_vkResetCommandBuffer(fg_dispCmd, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    afg_vkBeginCommandBuffer(fg_dispCmd, &bi);

    fg_barrier(fg_dispCmd, fg_swapImages[imgIdx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    fg_copy_img(fg_dispCmd, srcImage, fg_swapImages[imgIdx], fg_outputW, fg_outputH);
    fg_barrier(fg_dispCmd, fg_swapImages[imgIdx], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    afg_vkEndCommandBuffer(fg_dispCmd);

    VkSemaphore waits[2];
    VkPipelineStageFlags stages[2] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    uint32_t waitCount = 0;
    waits[waitCount++] = fg_acquireSem;
    if (waitEvalSem != VK_NULL_HANDLE) waits[waitCount++] = waitEvalSem;

    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = waitCount; si.pWaitSemaphores = waits; si.pWaitDstStageMask = stages;
    si.commandBufferCount = 1; si.pCommandBuffers = &fg_dispCmd;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &fg_presentSems[imgIdx];

    pthread_mutex_lock(&fg_queueMu);   // also excludes vkDeviceWaitIdle on the render thread
    VkResult sr = afg_vkQueueSubmit(fg_presentQueue, 1, &si, fg_dispFence);
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &fg_presentSems[imgIdx];
    pi.swapchainCount = 1; pi.pSwapchains = &fg_swapchain; pi.pImageIndices = &imgIdx;
    fg_reflex_marker(reflexId, isReal ? VK_LATENCY_MARKER_PRESENT_START_NV : VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_START_NV);
    VkResult pr = (sr == VK_SUCCESS) ? afg_vkQueuePresentKHR(fg_presentQueue, &pi) : sr;
    fg_reflex_marker(reflexId, isReal ? VK_LATENCY_MARKER_PRESENT_END_NV : VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_END_NV);
    pthread_mutex_unlock(&fg_queueMu);

    if (pr == VK_ERROR_OUT_OF_DATE_KHR) { fg_dispSwapLost = 1; return 0; }
    if (pr != VK_SUCCESS && pr != VK_SUBOPTIMAL_KHR) { fg_dispSwapLost = 1; return 0; }
    return 1;
}

static void fg_sleep_until(int64_t targetNs)
{
    int64_t now = fg_now_ns();
    if (targetNs <= now) return;
    // Cap sleep to 60 ms to avoid stalling on hitches.
    if (targetNs - now > 60000000LL) targetNs = now + 60000000LL;
    struct timespec ts;
    ts.tv_sec = targetNs / 1000000000LL;
    ts.tv_nsec = targetNs % 1000000000LL;
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {
        if (fg_dispStop) break;
    }
}

static void *fg_display_main(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&fg_dispMu);
        while (fg_dispCount == 0 && !fg_dispStop) pthread_cond_wait(&fg_dispCv, &fg_dispMu);
        if (fg_dispStop) { pthread_mutex_unlock(&fg_dispMu); break; }
        int idx = fg_dispQueue[fg_dispHead];
        fg_dispHead = (fg_dispHead + 1) % FG_SETS;
        fg_dispCount--;
        pthread_mutex_unlock(&fg_dispMu);

        FgSet *set = &fg_sets[idx];
        int total = set->count + 1;
        int64_t startNs = fg_now_ns();
        int64_t spanNs = set->frameNs;
        if (spanNs < 2000000LL) spanNs = 2000000LL;
        if (spanNs > 80000000LL) spanNs = 80000000LL;

        for (int i = 0; i < total; i++) {
            if (fg_dispStop || fg_dispSwapLost) break;
            if (i > 0) {
                int64_t dueNs = startNs + (spanNs * i) / total;
                // If the next real game frame is already waiting, don't sleep past it.
                pthread_mutex_lock(&fg_dispMu);
                int queued = fg_dispCount;
                pthread_mutex_unlock(&fg_dispMu);
                if (!queued) fg_sleep_until(dueNs);
            }
            VkImage src = (i < set->count) ? set->interp[i].image : set->real.image;
            if (!fg_present_one(src, i == 0 ? set->readySem : VK_NULL_HANDLE, set->reflexId, i == set->count)) break;
        }

        // Wait for the display command buffer before releasing the set back to the render thread.
        afg_vkWaitForFences(fg_device, 1, &fg_dispFence, VK_TRUE, FG_FENCE_TIMEOUT);
        pthread_mutex_lock(&fg_dispMu);
        set->busy = 0;
        pthread_cond_broadcast(&fg_dispCv);
        pthread_mutex_unlock(&fg_dispMu);
    }
    return NULL;
}

static void fg_stop_display_thread(void)
{
    if (!fg_dispThreadRunning) return;
    pthread_mutex_lock(&fg_dispMu);
    fg_dispStop = 1;
    pthread_cond_broadcast(&fg_dispCv);
    pthread_mutex_unlock(&fg_dispMu);
    pthread_join(fg_dispThread, NULL);
    fg_dispThreadRunning = 0;
    fg_dispStop = fg_dispHead = fg_dispTail = fg_dispCount = 0;
    for (int i = 0; i < FG_SETS; i++) fg_sets[i].busy = 0;
}

// ----------------------------------------------------------------------------------------
// Swapchain & per-resolution resources

static GLuint fg_create_raw_gl_tex(int w, int h, GLenum internalFmt, GLenum fmt, GLenum type)
{
    GLint prev = 0;
    afg_glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
    GLuint tex = 0;
    afg_glGenTextures(1, &tex);
    afg_glBindTexture(GL_TEXTURE_2D, tex);
    afg_glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internalFmt, w, h, 0, fmt, type, NULL);
    afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812f);
    afg_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812f);
    afg_glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
    return tex;
}

static void fg_renew_semaphore(VkSemaphore *semaphore)
{
    if (!*semaphore) return;
    VkSemaphore fresh = VK_NULL_HANDLE;
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (afg_vkCreateSemaphore(fg_device, &info, NULL, &fresh) != VK_SUCCESS) return;
    afg_vkDestroySemaphore(fg_device, *semaphore, NULL);
    *semaphore = fresh;
}

static void fg_release_sized(void)
{
    fg_stop_display_thread();
    if (fg_device) {
        afg_wait();   // consume the pending Vulkan signal, or the next session signals it twice
        if (afg_glFinish) afg_glFinish();
        pthread_mutex_lock(&fg_queueMu);
        afg_vkDeviceWaitIdle(fg_device);
        pthread_mutex_unlock(&fg_queueMu);
        if (fg_feature) { fg_ngxReleaseFeature(fg_feature); fg_feature = NULL; }
        // A lost swapchain can leave these signalled with nobody left to wait on them.
        fg_renew_semaphore(&fg_acquireSem);
        for (int s = 0; s < FG_SETS; s++) fg_renew_semaphore(&fg_sets[s].readySem);
        for (int i = 0; i < 3; i++) {
            if (fg_rawTex[i]) { afg_glDeleteTextures(1, &fg_rawTex[i]); fg_rawTex[i] = 0; }
        }
        for (int i = 0; i < FG_IMG_COUNT; i++) fg_destroy_image(&fg_images[i]);
        for (int s = 0; s < FG_SETS; s++) {
            for (int k = 0; k < FG_MAX_GENERATED; k++) fg_destroy_image(&fg_sets[s].interp[k]);
            fg_destroy_image(&fg_sets[s].real);
        }
        for (uint32_t i = 0; i < fg_swapCount; i++) {
            if (fg_presentSems[i]) { afg_vkDestroySemaphore(fg_device, fg_presentSems[i], NULL); fg_presentSems[i] = VK_NULL_HANDLE; }
        }
        if (fg_swapchain) { afg_vkDestroySwapchainKHR(fg_device, fg_swapchain, NULL); fg_swapchain = VK_NULL_HANDLE; }
    }
    fg_swapCount = 0;
    fg_renderW = fg_renderH = fg_outputW = fg_outputH = 0;
    fg_featW = fg_featH = fg_featRW = fg_featRH = 0;
    fg_inputsCaptured = fg_hudCaptured = fg_vkPending = 0;
    fg_dispSwapLost = 0;
    fg_presentedFrames = 0;
}

static int fg_transition_all_general(void)
{
    VkCommandBuffer cb = fg_sets[0].evalCmd;
    afg_vkWaitForFences(fg_device, 1, &fg_sets[0].evalFence, VK_TRUE, UINT64_MAX);
    afg_vkResetFences(fg_device, 1, &fg_sets[0].evalFence);
    afg_vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    afg_vkBeginCommandBuffer(cb, &bi);
    for (int i = 0; i < FG_IMG_COUNT; i++) {
        if (!fg_images[i].image) continue;
        fg_barrier(cb, fg_images[i].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
        if (fg_images[i].texture)
            fg_barrier(cb, fg_images[i].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, fg_queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
    }
    for (int s = 0; s < FG_SETS; s++) {
        if (fg_sets[s].real.image) fg_barrier(cb, fg_sets[s].real.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
        for (int k = 0; k < FG_MAX_GENERATED; k++)
            if (fg_sets[s].interp[k].image) fg_barrier(cb, fg_sets[s].interp[k].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    }
    afg_vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    if (fg_sharedQueue) pthread_mutex_lock(&fg_queueMu);
    VkResult r = afg_vkQueueSubmit(fg_queue, 1, &si, fg_sets[0].evalFence);
    if (fg_sharedQueue) pthread_mutex_unlock(&fg_queueMu);
    if (!fg_vk_ok(r, "transition FG images")) return 0;
    afg_vkWaitForFences(fg_device, 1, &fg_sets[0].evalFence, VK_TRUE, UINT64_MAX);
    return 1;
}

// ----------------------------------------------------------------------------------------
// Camera matrix math (column-major -> NGX row-major)

static void fg_identity(float *m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void fg_mul(float *out, const float *a, const float *b)
{
    float p[16] = {0};
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 4; k++) p[c * 4 + r] += a[k * 4 + r] * b[c * 4 + k];
    memcpy(out, p, sizeof(p));
}

static int fg_invert(float *out, const float *m)
{
    float rows[4][8] = {{0}};
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) rows[r][c] = m[c * 4 + r];
        rows[r][r + 4] = 1.0f;
    }
    for (int c = 0; c < 4; c++) {
        int pivot = c;
        for (int r = c + 1; r < 4; r++) if (fabsf(rows[r][c]) > fabsf(rows[pivot][c])) pivot = r;
        if (fabsf(rows[pivot][c]) < 1e-8f) return 0;
        for (int i = 0; i < 8; i++) { float t = rows[c][i]; rows[c][i] = rows[pivot][i]; rows[pivot][i] = t; }
        float s = rows[c][c];
        for (int i = 0; i < 8; i++) rows[c][i] /= s;
        for (int r = 0; r < 4; r++) if (r != c) {
            float f = rows[r][c];
            for (int i = 0; i < 8; i++) rows[r][i] -= f * rows[c][i];
        }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[c * 4 + r] = rows[r][c + 4];
    return 1;
}

static void fg_transpose_to_rowmajor(float dst[16], const float src[16])
{
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) dst[r * 4 + c] = src[c * 4 + r];
}

// ----------------------------------------------------------------------------------------
// Public AFG API

int afg_init(AfgLog log, AfgGetProc getProc, const wchar_t *runtimeDirectory, AfgWindow window)
{
    if (fg_initialized) return fg_ready && fg_sdlWindow == window;
    fg_logger = log;
    fg_sdlWindow = window;
    if (!window || !runtimeDirectory) return 0;

    // Load SDL3 window property symbols from the game's already-loaded original SDL3.
    void *sdl = dlopen("libSDL3.aurora-original.so", RTLD_NOW | RTLD_NOLOAD);
    if (!sdl) sdl = RTLD_DEFAULT;
    fg_sdl_get_props = dlsym(sdl, "SDL_GetWindowProperties");
    fg_sdl_get_ptr_prop = dlsym(sdl, "SDL_GetPointerProperty");
    fg_sdl_get_num_prop = dlsym(sdl, "SDL_GetNumberProperty");
    fg_sdl_get_flags = dlsym(sdl, "SDL_GetWindowFlags");
    fg_sdl_get_size = dlsym(sdl, "SDL_GetWindowSize");
    if (!fg_sdl_get_props || !fg_sdl_get_ptr_prop || !fg_sdl_get_num_prop) {
        snprintf(fg_statusText, sizeof(fg_statusText), "SDL3 window properties unavailable");
        FG_LOG("framegen: %s", fg_statusText);
        return 0;
    }

    uint32_t props = fg_sdl_get_props(window);
    void *wlDisplay = fg_sdl_get_ptr_prop(props, "SDL.window.wayland.display", NULL);
    void *wlSurface = fg_sdl_get_ptr_prop(props, "SDL.window.wayland.surface", NULL);
    void *x11Display = fg_sdl_get_ptr_prop(props, "SDL.window.x11.display", NULL);
    unsigned long x11Window = (unsigned long)fg_sdl_get_num_prop(props, "SDL.window.x11.window", 0);

    if (wlDisplay && wlSurface) {
        if (!fg_wayland_init(wlDisplay, wlSurface)) {
            snprintf(fg_statusText, sizeof(fg_statusText), "Wayland subsurface setup failed");
            return 0;
        }
    } else if (x11Display && x11Window) {
        if (!fg_x11_init(x11Display, x11Window)) {
            snprintf(fg_statusText, sizeof(fg_statusText), "X11 overlay setup failed");
            return 0;
        }
    } else {
        snprintf(fg_statusText, sizeof(fg_statusText), "Unsupported SDL3 video backend");
        FG_LOG("framegen: %s", fg_statusText);
        return 0;
    }

#define AFG_GL_LOAD(ret, name, args) \
    afg_gl##name = (ret (*) args)getProc("gl" #name); \
    if (!afg_gl##name) { snprintf(fg_statusText, sizeof(fg_statusText), "Missing gl%s", #name); return 0; }
    AFG_GL_FUNCS(AFG_GL_LOAD)
#undef AFG_GL_LOAD

    fg_vkLib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    fg_ngxLib = dlopen("libnvidia-ngx.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!fg_vkLib || !fg_ngxLib) {
        snprintf(fg_statusText, sizeof(fg_statusText), "Vulkan or NVIDIA NGX library missing");
        return 0;
    }
    afg_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(fg_vkLib, "vkGetInstanceProcAddr");
    if (!afg_vkGetInstanceProcAddr) return 0;
    afg_vkCreateInstance = (PFN_vkCreateInstance)afg_vkGetInstanceProcAddr(NULL, "vkCreateInstance");

#define NGX_LOAD(var, name) var = dlsym(fg_ngxLib, name); if (!var) { snprintf(fg_statusText, sizeof(fg_statusText), "Missing %s", name); return 0; }
    NGX_LOAD(fg_ngxRequiredExtensions, "NVSDK_NGX_VULKAN_RequiredExtensions")
    NGX_LOAD(fg_ngxInit, "NVSDK_NGX_VULKAN_Init_ProjectID_Ext")
    NGX_LOAD(fg_ngxShutdown1, "NVSDK_NGX_VULKAN_Shutdown1")
    NGX_LOAD(fg_ngxGetCapabilityParameters, "NVSDK_NGX_VULKAN_GetCapabilityParameters")
    NGX_LOAD(fg_ngxAllocateParameters, "NVSDK_NGX_VULKAN_AllocateParameters")
    NGX_LOAD(fg_ngxDestroyParameters, "NVSDK_NGX_VULKAN_DestroyParameters")
    NGX_LOAD(fg_ngxCreateFeature1, "NVSDK_NGX_VULKAN_CreateFeature1")
    NGX_LOAD(fg_ngxEvaluateFeature, "NVSDK_NGX_VULKAN_EvaluateFeature")
    NGX_LOAD(fg_ngxReleaseFeature, "NVSDK_NGX_VULKAN_ReleaseFeature")
#undef NGX_LOAD

    unsigned nNgxInst = 0, nNgxDev = 0;
    const char **ngxInstExts = NULL, **ngxDevExts = NULL;
    if (NVSDK_NGX_FAILED(fg_ngxRequiredExtensions(&nNgxInst, &ngxInstExts, &nNgxDev, &ngxDevExts))) {
        snprintf(fg_statusText, sizeof(fg_statusText), "NGX RequiredExtensions failed");
        return 0;
    }

    const char *instExts[32];
    uint32_t nInstExts = 0;
    const char *baseInst[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        fg_backend == 1 ? VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME : VK_KHR_XLIB_SURFACE_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME
    };
    for (unsigned i = 0; i < 4; i++) instExts[nInstExts++] = baseInst[i];
    for (unsigned i = 0; i < nNgxInst && nInstExts < 32; i++) {
        int dup = 0;
        for (uint32_t j = 0; j < nInstExts; j++) if (!strcmp(instExts[j], ngxInstExts[i])) dup = 1;
        if (!dup) instExts[nInstExts++] = ngxInstExts[i];
    }

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Aurora Shaders Frame Generation";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = nInstExts;
    ici.ppEnabledExtensionNames = instExts;
    if (!fg_vk_ok(afg_vkCreateInstance(&ici, NULL, &fg_instance), "create Vulkan instance")) return 0;

#define VK_LOAD_I(n) afg_##n = (PFN_##n)afg_vkGetInstanceProcAddr(fg_instance, #n);
    AFG_VK_FUNCS(VK_LOAD_I)
#undef VK_LOAD_I
    afg_vkCreateWaylandSurfaceKHR = (PFN_vkCreateWaylandSurfaceKHR)afg_vkGetInstanceProcAddr(fg_instance, "vkCreateWaylandSurfaceKHR");
    afg_vkCreateXlibSurfaceKHR = (PFN_vkCreateXlibSurfaceKHR)afg_vkGetInstanceProcAddr(fg_instance, "vkCreateXlibSurfaceKHR");

    if (fg_backend == 1) {
        if (!afg_vkCreateWaylandSurfaceKHR) { snprintf(fg_statusText, sizeof(fg_statusText), "vkCreateWaylandSurfaceKHR missing"); return 0; }
        VkWaylandSurfaceCreateInfoKHR sci = {VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR};
        sci.display = fg_wlDisplay; sci.surface = fg_wlSurface;
        if (!fg_vk_ok(afg_vkCreateWaylandSurfaceKHR(fg_instance, &sci, NULL, &fg_surface), "create Wayland Vulkan surface")) return 0;
    } else {
        if (!afg_vkCreateXlibSurfaceKHR) { snprintf(fg_statusText, sizeof(fg_statusText), "vkCreateXlibSurfaceKHR missing"); return 0; }
        VkXlibSurfaceCreateInfoKHR sci = {VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR};
        sci.dpy = fg_x11Display; sci.window = fg_x11Child;
        if (!fg_vk_ok(afg_vkCreateXlibSurfaceKHR(fg_instance, &sci, NULL, &fg_surface), "create Xlib Vulkan surface")) return 0;
    }

    uint32_t np = 8; VkPhysicalDevice physList[8];
    if (!fg_vk_ok(afg_vkEnumeratePhysicalDevices(fg_instance, &np, physList), "enumerate GPUs")) return 0;
    unsigned char glUuid[VK_UUID_SIZE] = {0};
    afg_glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, glUuid);
    for (uint32_t i = 0; i < np; i++) {
        VkPhysicalDeviceIDProperties idp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &idp};
        afg_vkGetPhysicalDeviceProperties2(physList[i], &p2);
        if (p2.properties.vendorID == 0x10DE && !memcmp(idp.deviceUUID, glUuid, VK_UUID_SIZE)) {
            fg_phys = physList[i];
            FG_LOG("framegen: GPU %s (matched GL UUID)", p2.properties.deviceName);
            break;
        }
    }
    if (!fg_phys) { snprintf(fg_statusText, sizeof(fg_statusText), "No NVIDIA GPU matching GL context"); return 0; }

    uint32_t nqf = 32; VkQueueFamilyProperties qf[32];
    afg_vkGetPhysicalDeviceQueueFamilyProperties(fg_phys, &nqf, qf);
    fg_queueFamily = UINT32_MAX;
    uint32_t qCount = 1;
    for (uint32_t i = 0; i < nqf; i++) {
        VkBool32 sup = VK_FALSE;
        afg_vkGetPhysicalDeviceSurfaceSupportKHR(fg_phys, i, fg_surface, &sup);
        if (sup && (qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
            fg_queueFamily = i;
            qCount = qf[i].queueCount >= 2 ? 2 : 1;
            break;
        }
    }
    if (fg_queueFamily == UINT32_MAX) { snprintf(fg_statusText, sizeof(fg_statusText), "No graphics/present queue"); return 0; }
    fg_sharedQueue = (qCount < 2);

    uint32_t nAvail = 0;
    afg_vkEnumerateDeviceExtensionProperties(fg_phys, NULL, &nAvail, NULL);
    VkExtensionProperties *avail = (VkExtensionProperties *)calloc(nAvail, sizeof(*avail));
    if (!avail) return 0;
    afg_vkEnumerateDeviceExtensionProperties(fg_phys, NULL, &nAvail, avail);

    const char *devExts[64];
    uint32_t nDevExts = 0;
    const char *reqDev[] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
        "VK_NVX_binary_import",
        "VK_NVX_image_view_handle",
        "VK_KHR_push_descriptor",
        "VK_NV_low_latency2"
    };
    for (unsigned i = 0; i < sizeof(reqDev) / sizeof(*reqDev) && nDevExts < 64; i++) {
        int ok = 0;
        for (uint32_t j = 0; j < nAvail; j++) if (!strcmp(avail[j].extensionName, reqDev[i])) { ok = 1; break; }
        if (ok) devExts[nDevExts++] = reqDev[i];
        else if (i < 5) { free(avail); snprintf(fg_statusText, sizeof(fg_statusText), "Missing %s", reqDev[i]); return 0; }
    }
    for (unsigned i = 0; i < nNgxDev && nDevExts < 64; i++) {
        int ok = 0, dup = 0;
        for (uint32_t j = 0; j < nAvail; j++) if (!strcmp(avail[j].extensionName, ngxDevExts[i])) { ok = 1; break; }
        for (uint32_t j = 0; j < nDevExts; j++) if (!strcmp(devExts[j], ngxDevExts[i])) { dup = 1; break; }
        if (ok && !dup) devExts[nDevExts++] = ngxDevExts[i];
    }
    free(avail);

    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    afg_vkGetPhysicalDeviceFeatures2(fg_phys, &f2);
    f2.features.robustBufferAccess = VK_FALSE;
    f13.robustImageAccess = VK_FALSE;

    float prios[2] = {1.0f, 1.0f};
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = fg_queueFamily; qci.queueCount = qCount; qci.pQueuePriorities = prios;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = nDevExts; dci.ppEnabledExtensionNames = devExts;
    if (!fg_vk_ok(afg_vkCreateDevice(fg_phys, &dci, NULL, &fg_device), "create Vulkan device")) return 0;

#define VK_LOAD_D(n) { PFN_vkVoidFunction fn = afg_vkGetDeviceProcAddr(fg_device, #n); if (fn) afg_##n = (PFN_##n)fn; }
    AFG_VK_FUNCS(VK_LOAD_D)
#undef VK_LOAD_D

    afg_vkGetDeviceQueue(fg_device, fg_queueFamily, 0, &fg_queue);
    afg_vkGetDeviceQueue(fg_device, fg_queueFamily, qCount >= 2 ? 1 : 0, &fg_presentQueue);
    afg_vkGetPhysicalDeviceMemoryProperties(fg_phys, &fg_memProps);

    // Initialize NGX on this shared Vulkan device (aud_dlss.c will reuse it via aud_init_shared).
    const wchar_t *paths[] = {runtimeDirectory};
    NVSDK_NGX_FeatureCommonInfo info;
    memset(&info, 0, sizeof(info));
    info.PathListInfo.Path = paths;
    info.PathListInfo.Length = 1;
    info.LoggingInfo.LoggingCallback = fg_ngx_log;
    info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
    NVSDK_NGX_Result nr = fg_ngxInit("a3f1c9e2-7b4d-4e8a-9c6f-5d2b8e1a4f70", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0",
                                     runtimeDirectory, fg_instance, fg_phys, fg_device,
                                     afg_vkGetInstanceProcAddr, afg_vkGetDeviceProcAddr, NVSDK_NGX_Version_API, &info);
    if (NVSDK_NGX_FAILED(nr)) {
        snprintf(fg_statusText, sizeof(fg_statusText), "NGX init failed (0x%x)", (unsigned)nr);
        FG_LOG("framegen: %s", fg_statusText);
        return 0;
    }
    fg_ngxReady = 1;

    NVSDK_NGX_Parameter *cap = NULL;
    nr = fg_ngxGetCapabilityParameters(&cap);
    if (NVSDK_NGX_FAILED(nr) || !cap) {
        snprintf(fg_statusText, sizeof(fg_statusText), "NGX capability query failed");
        return 0;
    }
    int fgAvail = 0, needsDrv = 0, initRes = 0;
    unsigned mfgMax = 1;
    fg_ngx_get_i(cap, NVSDK_NGX_Parameter_FrameGeneration_Available, &fgAvail);
    fg_ngx_get_i(cap, NVSDK_NGX_Parameter_FrameGeneration_NeedsUpdatedDriver, &needsDrv);
    fg_ngx_get_i(cap, NVSDK_NGX_Parameter_FrameGeneration_FeatureInitResult, &initRes);
    fg_ngx_get_ui(cap, NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax, &mfgMax);
    fg_ngxDestroyParameters(cap);
    FG_LOG("framegen: NGX DLSS-G available=%d needsDriver=%d initResult=0x%x maxGenerated=%u (up to %ux)",
           fgAvail, needsDrv, initRes, mfgMax, mfgMax + 1);
    if (!fgAvail) {
        snprintf(fg_statusText, sizeof(fg_statusText), "DLSS-G unavailable (0x%x)", (unsigned)initRes);
        return 0;
    }
    fg_maxGenerated = mfgMax > FG_MAX_GENERATED ? FG_MAX_GENERATED : (mfgMax < 1 ? 1 : mfgMax);

    fg_ngxAllocateParameters(&fg_params);
    if (!fg_params) return 0;

    // Command pools, fences, and semaphores.
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = fg_queueFamily;
    if (!fg_vk_ok(afg_vkCreateCommandPool(fg_device, &pci, NULL, &fg_evalPool), "create eval pool") ||
        !fg_vk_ok(afg_vkCreateCommandPool(fg_device, &pci, NULL, &fg_dispPool), "create display pool")) return 0;

    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    for (int s = 0; s < FG_SETS; s++) {
        cai.commandPool = fg_evalPool;
        if (!fg_vk_ok(afg_vkAllocateCommandBuffers(fg_device, &cai, &fg_sets[s].evalCmd), "alloc eval cmd")) return 0;
        VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (!fg_vk_ok(afg_vkCreateFence(fg_device, &fci, NULL, &fg_sets[s].evalFence), "create eval fence")) return 0;
        VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (!fg_vk_ok(afg_vkCreateSemaphore(fg_device, &sci, NULL, &fg_sets[s].readySem), "create ready sem")) return 0;
    }
    cai.commandPool = fg_dispPool;
    if (!fg_vk_ok(afg_vkAllocateCommandBuffers(fg_device, &cai, &fg_dispCmd), "alloc disp cmd")) return 0;
    VkFenceCreateInfo dfci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    dfci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (!fg_vk_ok(afg_vkCreateFence(fg_device, &dfci, NULL, &fg_dispFence), "create disp fence")) return 0;
    VkSemaphoreCreateInfo asci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (!fg_vk_ok(afg_vkCreateSemaphore(fg_device, &asci, NULL, &fg_acquireSem), "create acquire sem")) return 0;

    if (afg_vkSetLatencySleepModeNV && afg_vkLatencySleepNV && afg_vkSetLatencyMarkerNV && afg_vkWaitSemaphores) {
        VkSemaphoreTypeCreateInfo tci = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        tci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        tci.initialValue = 0;
        VkSemaphoreCreateInfo rsci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &tci};
        if (afg_vkCreateSemaphore(fg_device, &rsci, NULL, &fg_reflexSem) == VK_SUCCESS) {
            fg_reflexReady = 1;
            FG_LOG("framegen: NVIDIA Reflex (VK_NV_low_latency2) ready");
        }
    }

    if (!fg_shared_semaphore(&fg_glReady, &fg_glReadyName) ||
        !fg_shared_semaphore(&fg_vkReady, &fg_vkReadyName) ||
        !fg_create_conversion()) return 0;

    fg_initialized = fg_ready = 1;
    snprintf(fg_statusText, sizeof(fg_statusText), "Ready (NGX, up to %ux)", fg_maxGenerated + 1);
    FG_LOG("framegen: Linux NGX DLSS-G initialized (queues=%u, max=%ux)", qCount, fg_maxGenerated + 1);
    return 1;
}

int afg_configure(int renderWidth, int renderHeight, int outputWidth, int outputHeight)
{
    if (!fg_ready || !afg_size_ready(renderWidth, renderHeight, outputWidth, outputHeight)) return 0;
    if (fg_swapchain && !fg_dispSwapLost && renderWidth == fg_renderW && renderHeight == fg_renderH &&
        outputWidth == fg_outputW && outputHeight == fg_outputH) return 1;

    fg_release_sized();
    fg_wayland_update_scale(outputWidth);
    fg_x11_resize(outputWidth, outputHeight, 1);

    VkSurfaceCapabilitiesKHR caps;
    if (!fg_vk_ok(afg_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(fg_phys, fg_surface, &caps), "surface capabilities")) return 0;
    uint32_t nFmt = 0;
    afg_vkGetPhysicalDeviceSurfaceFormatsKHR(fg_phys, fg_surface, &nFmt, NULL);
    VkSurfaceFormatKHR fmts[32];
    if (nFmt > 32) nFmt = 32;
    afg_vkGetPhysicalDeviceSurfaceFormatsKHR(fg_phys, fg_surface, &nFmt, fmts);
    VkSurfaceFormatKHR chosen = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (uint32_t i = 0; i < nFmt; i++) {
        if ((fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM || fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM) &&
            fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chosen = fmts[i]; break; }
    }
    fg_swapFormat = chosen.format;

    uint32_t nModes = 0;
    afg_vkGetPhysicalDeviceSurfacePresentModesKHR(fg_phys, fg_surface, &nModes, NULL);
    VkPresentModeKHR modes[16];
    if (nModes > 16) nModes = 16;
    afg_vkGetPhysicalDeviceSurfacePresentModesKHR(fg_phys, fg_surface, &nModes, modes);
    // Prefer MAILBOX (tear-free, non-blocking for paced display thread), then IMMEDIATE, then FIFO.
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    for (uint32_t i = 0; i < nModes; i++) if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    for (uint32_t i = 0; i < nModes; i++) if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) { presentMode = VK_PRESENT_MODE_MAILBOX_KHR; break; }

    uint32_t imgCount = caps.minImageCount + 2;
    if (imgCount < 4) imgCount = 4;
    if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) imgCount = caps.maxImageCount;
    if (imgCount > FG_MAX_SWAP_IMAGES) imgCount = FG_MAX_SWAP_IMAGES;

    VkSwapchainLatencyCreateInfoNV latCreate = {VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV};
    latCreate.latencyModeEnable = VK_TRUE;
    VkSwapchainCreateInfoKHR sci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, fg_reflexReady ? &latCreate : NULL};
    sci.surface = fg_surface;
    sci.minImageCount = imgCount;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent.width = (uint32_t)outputWidth;
    sci.imageExtent.height = (uint32_t)outputHeight;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) sci.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    sci.presentMode = presentMode;
    sci.clipped = VK_TRUE;
    if (!fg_vk_ok(afg_vkCreateSwapchainKHR(fg_device, &sci, NULL, &fg_swapchain), "create FG swapchain")) return 0;
    if (fg_reflexReady) {
        VkLatencySleepModeInfoNV mode = {VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV};
        mode.lowLatencyMode = VK_TRUE;
        mode.lowLatencyBoost = VK_TRUE;
        mode.minimumIntervalUs = 0;
        VkResult lr = afg_vkSetLatencySleepModeNV(fg_device, fg_swapchain, &mode);
        if (lr != VK_SUCCESS) {
            FG_LOG("framegen: Reflex vkSetLatencySleepModeNV failed (%d); continuing without Reflex", (int)lr);
            fg_reflexReady = 0;
        }
    }

    fg_swapCount = FG_MAX_SWAP_IMAGES;
    if (!fg_vk_ok(afg_vkGetSwapchainImagesKHR(fg_device, fg_swapchain, &fg_swapCount, fg_swapImages), "get swapchain images")) {
        fg_release_sized(); return 0;
    }
    for (uint32_t i = 0; i < fg_swapCount; i++) {
        VkSemaphoreCreateInfo sinfo = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (!fg_vk_ok(afg_vkCreateSemaphore(fg_device, &sinfo, NULL, &fg_presentSems[i]), "create present sem")) {
            fg_release_sized(); return 0;
        }
    }

    if (!fg_create_image(&fg_images[FG_IMG_COLOR], renderWidth, renderHeight, VK_FORMAT_R16G16B16A16_SFLOAT, GL_RGBA16F) ||
        !fg_create_image(&fg_images[FG_IMG_DEPTH], renderWidth, renderHeight, VK_FORMAT_R32_SFLOAT, GL_R32F) ||
        !fg_create_image(&fg_images[FG_IMG_MOTION], renderWidth, renderHeight, VK_FORMAT_R16G16_SFLOAT, GL_RG16F) ||
        !fg_create_image(&fg_images[FG_IMG_BACKBUFFER], outputWidth, outputHeight, VK_FORMAT_R8G8B8A8_UNORM, GL_RGBA8) ||
        !fg_create_image(&fg_images[FG_IMG_HUDLESS], outputWidth, outputHeight, VK_FORMAT_R8G8B8A8_UNORM, GL_RGBA8) ||
        !fg_create_image(&fg_images[FG_IMG_BACKBUFFER_TOP], outputWidth, outputHeight, fg_swapFormat, 0) ||
        !fg_create_image(&fg_images[FG_IMG_HUDLESS_TOP], outputWidth, outputHeight, fg_swapFormat, 0)) {
        fg_release_sized(); return 0;
    }
    fg_rawTex[AFG_COLOR] = fg_create_raw_gl_tex(renderWidth, renderHeight, GL_RGBA16F, 0x1908 /* GL_RGBA */, 0x1406 /* GL_FLOAT */);
    fg_rawTex[AFG_DEPTH] = fg_create_raw_gl_tex(renderWidth, renderHeight, GL_R32F, 0x1903 /* GL_RED */, 0x1406 /* GL_FLOAT */);
    fg_rawTex[AFG_MOTION] = fg_create_raw_gl_tex(renderWidth, renderHeight, GL_RG16F, 0x8227 /* GL_RG */, 0x1406 /* GL_FLOAT */);
    for (int s = 0; s < FG_SETS; s++) {
        if (!fg_create_image(&fg_sets[s].real, outputWidth, outputHeight, fg_swapFormat, 0)) { fg_release_sized(); return 0; }
        for (unsigned k = 0; k < fg_maxGenerated; k++) {
            if (!fg_create_image(&fg_sets[s].interp[k], outputWidth, outputHeight, fg_swapFormat, 0)) { fg_release_sized(); return 0; }
        }
    }

    if (!fg_transition_all_general()) { fg_release_sized(); return 0; }

    fg_renderW = renderWidth; fg_renderH = renderHeight;
    fg_outputW = outputWidth; fg_outputH = outputHeight;
    fg_dispStop = fg_dispHead = fg_dispTail = fg_dispCount = 0;
    if (pthread_create(&fg_dispThread, NULL, fg_display_main, NULL) != 0) {
        fg_release_sized(); return 0;
    }
    fg_dispThreadRunning = 1;
    FG_LOG("framegen: configured %dx%d -> %dx%d (swap=%u, fmt=%u, mode=%u)",
           renderWidth, renderHeight, outputWidth, outputHeight, fg_swapCount, (unsigned)fg_swapFormat, (unsigned)presentMode);
    return 1;
}

int afg_vulkan_context(AudVulkanContext *context)
{
    if (!fg_ready || !context) return 0;
    context->instance = fg_instance;
    context->physicalDevice = fg_phys;
    context->device = fg_device;
    context->queue = fg_queue;
    context->queueFamily = fg_queueFamily;
    context->getInstanceProcAddr = (void *)afg_vkGetInstanceProcAddr;
    context->getDeviceProcAddr = (void *)afg_vkGetDeviceProcAddr;
    return 1;
}

void afg_wait(void)
{
    if (!fg_vkPending) return;
    GLuint textures[4] = {
        fg_images[FG_IMG_DEPTH].texture, fg_images[FG_IMG_MOTION].texture,
        fg_images[FG_IMG_BACKBUFFER].texture, fg_images[FG_IMG_HUDLESS].texture
    };
    const GLenum layouts[4] = {GL_LAYOUT_GENERAL_EXT, GL_LAYOUT_GENERAL_EXT, GL_LAYOUT_GENERAL_EXT, GL_LAYOUT_GENERAL_EXT};
    afg_glWaitSemaphoreEXT(fg_vkReadyName, 0, NULL, 4, textures, layouts);
    fg_vkPending = 0;
}

unsigned afg_texture(int input)
{
    return (input >= AFG_COLOR && input <= AFG_MOTION) ? fg_rawTex[input] : 0;
}

int afg_capture_inputs(unsigned depth, unsigned motion, int linearDepth, const float *projection)
{
    if (!fg_swapchain || !depth || !motion || !projection) return 0;
    afg_wait();
    GLint oldProg = 0, oldVao = 0, oldAct = 0, oldDraw = 0, oldVp[4] = {0}, oldTex[2] = {0}, oldSamp[2] = {0};
    afg_glGetIntegerv(0x8b8d, &oldProg); afg_glGetIntegerv(0x85b5, &oldVao); afg_glGetIntegerv(0x84e0, &oldAct);
    afg_glGetIntegerv(0x8ca6, &oldDraw); afg_glGetIntegerv(GL_VIEWPORT, oldVp);
    const GLenum caps[6] = {GL_BLEND, GL_DEPTH_TEST, GL_SCISSOR_TEST, GL_CULL_FACE, GL_STENCIL_TEST, 0x8db9};
    GLboolean en[6];
    for (int i = 0; i < 6; i++) { en[i] = afg_glIsEnabled(caps[i]); afg_glDisable(caps[i]); }
    for (int i = 0; i < 2; i++) {
        afg_glActiveTexture(0x84c0 + i);
        afg_glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex[i]);
        afg_glGetIntegeri_v(0x8919, (GLuint)i, &oldSamp[i]);
        afg_glBindSampler((GLuint)i, 0);
        afg_glBindTexture(GL_TEXTURE_2D, i ? motion : depth);
    }
    afg_glBindFramebuffer(0x8ca9, fg_inputFbo);
    afg_glFramebufferTexture2D(0x8ca9, 0x8ce0, GL_TEXTURE_2D, fg_images[FG_IMG_DEPTH].texture, 0);
    afg_glFramebufferTexture2D(0x8ca9, 0x8ce1, GL_TEXTURE_2D, fg_images[FG_IMG_MOTION].texture, 0);
    const GLenum atts[2] = {0x8ce0, 0x8ce1};
    afg_glDrawBuffers(2, atts);
    afg_glUseProgram(fg_convProg);
    afg_glBindVertexArray(fg_convVao);
    afg_glUniform1i(afg_glGetUniformLocation(fg_convProg, "depthInput"), 0);
    afg_glUniform1i(afg_glGetUniformLocation(fg_convProg, "motionInput"), 1);
    afg_glUniform1i(afg_glGetUniformLocation(fg_convProg, "linearDepth"), linearDepth);
    afg_glUniform2f(afg_glGetUniformLocation(fg_convProg, "projectionDepth"), projection[10], projection[14]);
    afg_glViewport(0, 0, fg_renderW, fg_renderH);
    afg_glDrawArrays(GL_TRIANGLES, 0, 3);
    afg_glBindFramebuffer(0x8ca9, (GLuint)oldDraw);
    afg_glUseProgram((GLuint)oldProg);
    afg_glBindVertexArray((GLuint)oldVao);
    afg_glViewport(oldVp[0], oldVp[1], oldVp[2], oldVp[3]);
    for (int i = 0; i < 2; i++) {
        afg_glActiveTexture(0x84c0 + i);
        afg_glBindTexture(GL_TEXTURE_2D, (GLuint)oldTex[i]);
        afg_glBindSampler((GLuint)i, (GLuint)oldSamp[i]);
    }
    afg_glActiveTexture((GLenum)oldAct);
    for (int i = 0; i < 6; i++) if (en[i]) afg_glEnable(caps[i]);
    fg_inputsCaptured = 1;
    fg_hudCaptured = 0;
    return 1;
}

static void fg_capture_window(const FgImage *im)
{
    GLint oldRead = 0, oldDraw = 0, oldReadBuf = 0;
    afg_glGetIntegerv(0x8caa, &oldRead); afg_glGetIntegerv(0x8ca6, &oldDraw);
    afg_glBindFramebuffer(0x8ca8, 0);
    afg_glGetIntegerv(GL_READ_BUFFER, &oldReadBuf);
    afg_glReadBuffer(GL_BACK);
    afg_glBindFramebuffer(0x8ca9, fg_copyFbo);
    afg_glFramebufferTexture2D(0x8ca9, 0x8ce0, GL_TEXTURE_2D, im->texture, 0);
    GLboolean sc = afg_glIsEnabled(GL_SCISSOR_TEST), sr = afg_glIsEnabled(0x8db9);
    afg_glDisable(GL_SCISSOR_TEST); afg_glDisable(0x8db9);
    afg_glBlitFramebuffer(0, 0, fg_outputW, fg_outputH, 0, 0, fg_outputW, fg_outputH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (sc) afg_glEnable(GL_SCISSOR_TEST);
    if (sr) afg_glEnable(0x8db9);
    afg_glBindFramebuffer(0x8ca9, (GLuint)oldDraw);
    afg_glReadBuffer((GLenum)oldReadBuf);
    afg_glBindFramebuffer(0x8ca8, (GLuint)oldRead);
}

int afg_capture_hudless(void)
{
    if (!fg_inputsCaptured || fg_hudCaptured) return 0;
    afg_wait();
    fg_capture_window(&fg_images[FG_IMG_HUDLESS]);
    fg_hudCaptured = 1;
    return 1;
}

int afg_present(unsigned frameIndex, const float *scene, const float *previous, const float *jitter, int reset, int generatedFrames)
{
    (void)frameIndex;
    if (!fg_swapchain || fg_dispSwapLost || !fg_inputsCaptured || !fg_hudCaptured) return 0;
    if (fg_sdl_get_flags && (fg_sdl_get_flags(fg_sdlWindow) & (0x8ULL | 0x40ULL))) return 0; // HIDDEN or MINIMIZED

    // Compute camera matrices (same projection conversion as Windows aud_framegen.cpp, transposed to NGX row-major).
    float proj[16], prevProj[16], conv[16], invProj[16], reproj[16], invReproj[16], trans[16], curVP[16], prevVP[16], invVP[16];
    memcpy(proj, scene + 48, sizeof(proj)); proj[8] = proj[9] = 0.0f;
    memcpy(prevProj, previous + 48, sizeof(prevProj)); prevProj[8] = prevProj[9] = 0.0f;
    fg_identity(conv); conv[5] = -1.0f; conv[10] = conv[14] = 0.5f;
    fg_mul(proj, conv, proj);
    fg_mul(prevProj, conv, prevProj);
    if (!fg_invert(invProj, proj)) return 0;
    fg_mul(curVP, proj, scene + 32);
    fg_mul(prevVP, prevProj, previous + 32);
    if (!fg_invert(invVP, curVP)) return 0;
    fg_identity(trans);
    for (int a = 0; a < 3; a++) trans[12 + a] = scene[132 + a] - previous[132 + a];
    fg_mul(reproj, trans, invVP);
    fg_mul(reproj, prevVP, reproj);
    if (!fg_invert(invReproj, reproj)) return 0;

    float nearZ = scene[144], farZ = scene[145];
    if (!isfinite(nearZ) || nearZ <= 0.0f || farZ <= nearZ) return 0;
    float fov = 2.0f * atanf(1.0f / fabsf(proj[5]));
    float aspect = (float)fg_renderW / (float)fg_renderH;

    float rmViewToClip[16], rmClipToView[16], rmLens[16], rmClipToPrev[16], rmPrevToClip[16];
    fg_transpose_to_rowmajor(rmViewToClip, proj);
    fg_transpose_to_rowmajor(rmClipToView, invProj);
    fg_identity(rmLens);
    fg_transpose_to_rowmajor(rmClipToPrev, reproj);
    fg_transpose_to_rowmajor(rmPrevToClip, invReproj);

    unsigned wantCount = generatedFrames > 0 ? (unsigned)generatedFrames : 1;
    if (wantCount > fg_maxGenerated) wantCount = fg_maxGenerated;

    uint64_t reflexId = ++fg_reflexId;
    fg_reflex_marker(reflexId, VK_LATENCY_MARKER_SIMULATION_START_NV);
    fg_reflex_marker(reflexId, VK_LATENCY_MARKER_SIMULATION_END_NV);

    // Acquire next output set (wait only if this set is still being displayed).
    int setIdx = (int)(fg_sequence & 1);
    FgSet *set = &fg_sets[setIdx];
    pthread_mutex_lock(&fg_dispMu);
    while (set->busy && !fg_dispStop) pthread_cond_wait(&fg_dispCv, &fg_dispMu);
    pthread_mutex_unlock(&fg_dispMu);
    if (fg_dispStop || fg_dispSwapLost) return 0;

    // Capture final backbuffer (with HUD + Aurora menu) and signal GL -> Vulkan.
    // Nothing may return between this signal and the submission that waits on it.
    afg_wait();
    fg_capture_window(&fg_images[FG_IMG_BACKBUFFER]);
    GLuint textures[4] = {
        fg_images[FG_IMG_DEPTH].texture, fg_images[FG_IMG_MOTION].texture,
        fg_images[FG_IMG_BACKBUFFER].texture, fg_images[FG_IMG_HUDLESS].texture
    };
    const GLenum layouts[4] = {GL_LAYOUT_GENERAL_EXT, GL_LAYOUT_GENERAL_EXT, GL_LAYOUT_GENERAL_EXT, GL_LAYOUT_GENERAL_EXT};
    afg_glSignalSemaphoreEXT(fg_glReadyName, 0, NULL, 4, textures, layouts);
    afg_glFlush();

    afg_vkWaitForFences(fg_device, 1, &set->evalFence, VK_TRUE, UINT64_MAX);
    afg_vkResetFences(fg_device, 1, &set->evalFence);
    afg_vkResetCommandBuffer(set->evalCmd, 0);
    VkCommandBuffer cb = set->evalCmd;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    afg_vkBeginCommandBuffer(cb, &bi);

    // Acquire shared GL images into Vulkan.
    fg_barrier(cb, fg_images[FG_IMG_DEPTH].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_EXTERNAL, fg_queueFamily);
    fg_barrier(cb, fg_images[FG_IMG_MOTION].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_EXTERNAL, fg_queueFamily);
    fg_barrier(cb, fg_images[FG_IMG_BACKBUFFER].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_EXTERNAL, fg_queueFamily);
    fg_barrier(cb, fg_images[FG_IMG_HUDLESS].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_EXTERNAL, fg_queueFamily);

    // Flip OpenGL bottom-up color & HUD-less to Vulkan top-down, and snapshot real frame for display thread.
    fg_flip_blit(cb, fg_images[FG_IMG_BACKBUFFER].image, fg_images[FG_IMG_BACKBUFFER_TOP].image, fg_outputW, fg_outputH);
    fg_flip_blit(cb, fg_images[FG_IMG_HUDLESS].image, fg_images[FG_IMG_HUDLESS_TOP].image, fg_outputW, fg_outputH);
    fg_barrier(cb, fg_images[FG_IMG_BACKBUFFER_TOP].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    fg_barrier(cb, fg_images[FG_IMG_HUDLESS_TOP].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    fg_copy_img(cb, fg_images[FG_IMG_BACKBUFFER_TOP].image, set->real.image, fg_outputW, fg_outputH);

    // Lazily create the NGX DLSS-G feature for current sizes/format.
    if (!fg_feature || fg_featW != fg_outputW || fg_featH != fg_outputH ||
        fg_featRW != fg_renderW || fg_featRH != fg_renderH || fg_featFmt != fg_swapFormat) {
        if (fg_feature) {
            pthread_mutex_lock(&fg_queueMu);
            afg_vkDeviceWaitIdle(fg_device);
            pthread_mutex_unlock(&fg_queueMu);
            fg_ngxReleaseFeature(fg_feature);
            fg_feature = NULL;
        }
        fg_ngx_set_ui(fg_params, NVSDK_NGX_Parameter_CreationNodeMask, 1);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_Width, (unsigned)fg_outputW);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_Height, (unsigned)fg_outputH);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_InternalWidth, (unsigned)fg_renderW);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_InternalHeight, (unsigned)fg_renderH);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_BackbufferFormat, (unsigned)fg_swapFormat);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_DynamicResolution, 0);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_UserInterfaceRecompositionEnabled, 0);
        NVSDK_NGX_Result cr = fg_ngxCreateFeature1(fg_device, cb, NVSDK_NGX_Feature_FrameGeneration, fg_params, &fg_feature);
        if (NVSDK_NGX_FAILED(cr) || !fg_feature) {
            fg_feature = NULL;
            snprintf(fg_statusText, sizeof(fg_statusText), "DLSS-G create failed (0x%x)", (unsigned)cr);
            FG_LOG("framegen: %s", fg_statusText);
            wantCount = 0;
        } else {
            fg_featW = fg_outputW; fg_featH = fg_outputH;
            fg_featRW = fg_renderW; fg_featRH = fg_renderH;
            fg_featFmt = fg_swapFormat;
            reset = 1;
            FG_LOG("framegen: NGX DLSS-G feature created %dx%d (internal %dx%d)", fg_outputW, fg_outputH, fg_renderW, fg_renderH);
        }
    }

    int actualGenerated = 0;
    if (fg_feature && wantCount > 0) {
        NVSDK_NGX_Resource_VK backRes = fg_ngx_res(&fg_images[FG_IMG_BACKBUFFER_TOP], false);
        NVSDK_NGX_Resource_VK hudRes = fg_ngx_res(&fg_images[FG_IMG_HUDLESS_TOP], false);
        NVSDK_NGX_Resource_VK depthRes = fg_ngx_res(&fg_images[FG_IMG_DEPTH], false);
        NVSDK_NGX_Resource_VK mvecRes = fg_ngx_res(&fg_images[FG_IMG_MOTION], false);

        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_Backbuffer, &backRes);
        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_HUDLess, &hudRes);
        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_Depth, &depthRes);
        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_MVecs, &mvecRes);

        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraViewToClip, rmViewToClip);
        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_ClipToCameraView, rmClipToView);
        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_ClipToLensClip, rmLens);
        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_ClipToPrevClip, rmClipToPrev);
        fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_PrevClipToClip, rmPrevToClip);

        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_JitterOffsetX, jitter[0] * fg_renderW * 0.5f);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_JitterOffsetY, -jitter[1] * fg_renderH * 0.5f);
        // Direct NGX DLSS-G uses pixel-space motion vectors (scale 1.0, unlike Streamline's 1/res).
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_MvecScaleX, 1.0f);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_MvecScaleY, 1.0f);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraPinholeOffsetX, 0.0f);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraPinholeOffsetY, 0.0f);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraPosX, scene[132]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraPosY, scene[133]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraPosZ, scene[134]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraRightX, scene[80]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraRightY, scene[81]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraRightZ, scene[82]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraUpX, scene[84]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraUpY, scene[85]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraUpZ, scene[86]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraFwdX, -scene[88]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraFwdY, -scene[89]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraFwdZ, -scene[90]);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraNear, nearZ);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraFar, farZ);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraFOV, fov);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraAspectRatio, aspect);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_ColorBuffersHDR, 0);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_DepthInverted, 0);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_CameraMotionIncluded, 1);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_Reset, reset ? 1 : 0);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_AutomodeOverrideReset, 0);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_OrthoProjection, 0);
        fg_ngx_set_f(fg_params, NVSDK_NGX_DLSSG_Parameter_MvecInvalidValue, FLT_MAX);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_MvecDilated, 0);
        fg_ngx_set_i(fg_params, NVSDK_NGX_DLSSG_Parameter_MenuDetectionEnabled, 0);
        fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, wantCount);
        fg_ngx_set_ull(fg_params, NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, fg_sequence + 1);

        int evalOk = 1;
        for (unsigned k = 1; k <= wantCount; k++) {
            NVSDK_NGX_Resource_VK outRes = fg_ngx_res(&set->interp[k - 1], true);
            fg_ngx_set_ptr(fg_params, NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, &outRes);
            fg_ngx_set_ui(fg_params, NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, k);
            NVSDK_NGX_Result er = fg_ngxEvaluateFeature(cb, fg_feature, fg_params, NULL);
            if (NVSDK_NGX_FAILED(er)) {
                static int errLogCount = 0;
                if (errLogCount++ < 5) FG_LOG("framegen: NGX evaluate %u/%u failed (0x%x)", k, wantCount, (unsigned)er);
                evalOk = 0;
                break;
            }
        }
        // First frame after reset only primes DLSS-G's internal history; present real frame only.
        if (evalOk && !reset) actualGenerated = (int)wantCount;
        for (int k = 0; k < actualGenerated; k++)
            fg_barrier(cb, set->interp[k].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    }

    // Release shared GL images back to OpenGL.
    fg_barrier(cb, fg_images[FG_IMG_DEPTH].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, fg_queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
    fg_barrier(cb, fg_images[FG_IMG_MOTION].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, fg_queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
    fg_barrier(cb, fg_images[FG_IMG_BACKBUFFER].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, fg_queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
    fg_barrier(cb, fg_images[FG_IMG_HUDLESS].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, fg_queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
    afg_vkEndCommandBuffer(cb);

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSemaphore sigSems[2] = {fg_vkReady, set->readySem};
    VkLatencySubmissionPresentIdNV latSub = {VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV};
    latSub.presentID = reflexId;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, fg_reflexReady ? &latSub : NULL};
    si.waitSemaphoreCount = 1; si.pWaitSemaphores = &fg_glReady; si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 2; si.pSignalSemaphores = sigSems;

    fg_reflex_marker(reflexId, VK_LATENCY_MARKER_RENDERSUBMIT_START_NV);
    if (fg_sharedQueue) pthread_mutex_lock(&fg_queueMu);
    VkResult sr = afg_vkQueueSubmit(fg_queue, 1, &si, set->evalFence);
    if (fg_sharedQueue) pthread_mutex_unlock(&fg_queueMu);
    fg_reflex_marker(reflexId, VK_LATENCY_MARKER_RENDERSUBMIT_END_NV);
    if (!fg_vk_ok(sr, "submit FG evaluate")) return 0;

    int64_t nowNs = fg_now_ns();
    if (fg_lastSubmitNs > 0) {
        int64_t dt = nowNs - fg_lastSubmitNs;
        if (dt > 1000000LL && dt < 100000000LL)
            fg_smoothFrameNs = fg_smoothFrameNs ? (fg_smoothFrameNs * 7 + dt) / 8 : dt;
    }
    fg_lastSubmitNs = nowNs;
    fg_sequence++;

    // Hand off the output set to the paced display thread without blocking OpenGL.
    pthread_mutex_lock(&fg_dispMu);
    set->count = actualGenerated;
    set->frameNs = fg_smoothFrameNs ? fg_smoothFrameNs : 16666667LL;
    set->submitNs = nowNs;
    set->reflexId = reflexId;
    set->busy = 1;
    fg_dispQueue[fg_dispTail] = setIdx;
    fg_dispTail = (fg_dispTail + 1) % FG_SETS;
    fg_dispCount++;
    pthread_cond_signal(&fg_dispCv);
    pthread_mutex_unlock(&fg_dispMu);

    fg_vkPending = 1;
    fg_inputsCaptured = fg_hudCaptured = 0;
    fg_presentedFrames = (unsigned)(actualGenerated + 1);
    if (fg_presentedFrames > 1)
        snprintf(fg_statusText, sizeof(fg_statusText), fg_reflexReady ? "%ux active (NGX + Reflex)" : "%ux active (NGX)", fg_presentedFrames);
    else
        snprintf(fg_statusText, sizeof(fg_statusText), "Warming / suspended");
    // Sleep once this frame is on its way, so the wait delays the next frame's input
    // sampling and not a picture that is already finished.
    fg_reflex_sleep(reflexId);
    return 1;
}

void afg_stop(void)
{
    fg_release_sized();
    fg_wayland_hide();
    fg_x11_resize(0, 0, 0);
    fg_lastSubmitNs = fg_smoothFrameNs = 0;
}

void afg_shutdown(void)
{
    afg_stop();
    if (fg_device) {
        if (fg_glReadyName) afg_glDeleteSemaphoresEXT(1, &fg_glReadyName);
        if (fg_vkReadyName) afg_glDeleteSemaphoresEXT(1, &fg_vkReadyName);
        if (fg_glReady) afg_vkDestroySemaphore(fg_device, fg_glReady, NULL);
        if (fg_vkReady) afg_vkDestroySemaphore(fg_device, fg_vkReady, NULL);
        if (fg_acquireSem) afg_vkDestroySemaphore(fg_device, fg_acquireSem, NULL);
        if (fg_reflexSem) afg_vkDestroySemaphore(fg_device, fg_reflexSem, NULL);
        if (fg_dispFence) afg_vkDestroyFence(fg_device, fg_dispFence, NULL);
        for (int s = 0; s < FG_SETS; s++) {
            if (fg_sets[s].evalFence) afg_vkDestroyFence(fg_device, fg_sets[s].evalFence, NULL);
            if (fg_sets[s].readySem) afg_vkDestroySemaphore(fg_device, fg_sets[s].readySem, NULL);
            memset(&fg_sets[s], 0, sizeof(fg_sets[s]));
        }
        if (fg_evalPool) afg_vkDestroyCommandPool(fg_device, fg_evalPool, NULL);
        if (fg_dispPool) afg_vkDestroyCommandPool(fg_device, fg_dispPool, NULL);
        if (fg_convProg) afg_glDeleteProgram(fg_convProg);
        if (fg_convVao) afg_glDeleteVertexArrays(1, &fg_convVao);
        if (fg_copyFbo) afg_glDeleteFramebuffers(1, &fg_copyFbo);
        if (fg_inputFbo) afg_glDeleteFramebuffers(1, &fg_inputFbo);
        if (fg_params) { fg_ngxDestroyParameters(fg_params); fg_params = NULL; }
        if (fg_ngxReady && fg_ngxShutdown1) { NVSDK_NGX_Result sr = 0; fg_ngxShutdown1(fg_device, &sr); }
        afg_vkDestroyDevice(fg_device, NULL);
    }
    if (fg_surface) afg_vkDestroySurfaceKHR(fg_instance, fg_surface, NULL);
    if (fg_instance) afg_vkDestroyInstance(fg_instance, NULL);
    fg_wayland_shutdown();
    fg_x11_shutdown();
    fg_device = VK_NULL_HANDLE; fg_instance = VK_NULL_HANDLE; fg_surface = VK_NULL_HANDLE;
    fg_phys = VK_NULL_HANDLE; fg_evalPool = fg_dispPool = VK_NULL_HANDLE;
    fg_glReady = fg_vkReady = fg_acquireSem = fg_reflexSem = VK_NULL_HANDLE;
    fg_reflexReady = 0;
    fg_reflexId = 0;
    fg_dispFence = VK_NULL_HANDLE;
    fg_glReadyName = fg_vkReadyName = fg_convProg = fg_convVao = fg_copyFbo = fg_inputFbo = 0;
    fg_initialized = fg_ready = fg_ngxReady = fg_backend = 0;
    if (fg_ngxLib) { dlclose(fg_ngxLib); fg_ngxLib = NULL; }
    if (fg_vkLib) { dlclose(fg_vkLib); fg_vkLib = NULL; }
}

unsigned afg_presented_frames(void) { return fg_presentedFrames; }
const char *afg_status(void) { return fg_statusText; }
