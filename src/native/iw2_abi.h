#pragma once
// Infinite Warfare 2 (2026) — Microkernel Module ABI v1
// Stable C ABI shared between iw2_kernel (host), iw2_bridge (iw7-mod), and hot-swappable modules/*.dll.

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// v2: adds the scene-HDR injection callback (on_render_scene, appended to iw2_host_api_t).
// The v1 prefix of iw2_render_frame_t and of iw2_host_api_t is unchanged; a v1 module is refused.
#define IW2_ABI_VERSION 2u

typedef enum iw2_log_level_e {
    IW2_LOG_DEBUG = 0,
    IW2_LOG_INFO  = 1,
    IW2_LOG_WARN  = 2,
    IW2_LOG_ERROR = 3,
} iw2_log_level_t;

typedef enum iw2_module_flags_e {
    IW2_MOD_FLAG_NONE       = 0u,
    IW2_MOD_FLAG_HOT_RELOAD = 1u << 0,
    IW2_MOD_FLAG_RENDERER   = 1u << 1,
    IW2_MOD_FLAG_GAMEPLAY   = 1u << 2,
    IW2_MOD_FLAG_AUDIO      = 1u << 3,
    IW2_MOD_FLAG_AI         = 1u << 4,
    IW2_MOD_FLAG_UI         = 1u << 5,
} iw2_module_flags_t;

typedef struct iw2_module_info_s {
    uint32_t    abi_version;    // Must equal IW2_ABI_VERSION
    const char* name;           // Unique short module slug, e.g. "iw2_render"
    const char* version;        // Semver string, e.g. "0.1.0"
    const char* author;
    const char* description;
    uint32_t    flags;          // Bitmask of iw2_module_flags_t
} iw2_module_info_t;

// Frame & DX11 render event context (opaque COM pointers to avoid forcing d3d11.h in every module)
typedef struct iw2_render_frame_s {
    void*    d3d11_device;          // ID3D11Device*
    void*    d3d11_context;         // ID3D11DeviceContext*
    void*    dxgi_swapchain;        // IDXGISwapChain*
    void*    backbuffer_rtv;        // ID3D11RenderTargetView* (optional)
    void*    backbuffer_tex;        // ID3D11Texture2D*
    void*    depth_srv;             // ID3D11ShaderResourceView* (optional, detected or supplied)
    void*    depth_tex;             // ID3D11Texture2D* (optional)
    void*    d3d12_device;          // ID3D12Device* (optional, Stage 2)
    void*    d3d12_queue;           // ID3D12CommandQueue* (optional, Stage 2)
    uint32_t width;
    uint32_t height;
    uint64_t frame_index;
    float    delta_seconds;
    float    elapsed_seconds;
    float    camera_pos[3];
    float    camera_angles[3];
    float    fov_y_deg;
    float    near_plane;
    float    far_plane;

    // Bridge extension. The ABI v1 prefix above is unchanged for existing modules.
    // Matrices are row-major; row vectors transform by view * proj. D3D clip Z is [0,1].
    // far_z is zero for an infinite far plane. far_plane remains a finite effect range for v1.
    uint32_t camera_valid;
    float    camera_forward[3];
    float    near_z;
    float    far_z;
    float    view[16];
    float    proj[16];
    float    inv_proj[16];
    float    inv_view_proj[16];
} iw2_render_frame_t;

// Scene-HDR injection (ABI v2). The host calls this while the engine records its frame, on the
// engine's context (immediate OR deferred, see IW2_SCENE_DEFERRED), at the point where the lit HDR
// scene colour is complete and nothing has read it for post-processing yet (engine tonemap, bloom,
// SMAA, viewmodel overlay and HUD all come later).
//   * The module may only use d3d11_context. It must never touch the immediate context from here.
//   * The host saves and restores the context's pipeline state around the call (OM, RS, IA, VS/HS/DS/GS/PS,
//     PS SRVs 0..7, PS CB 0..1, PS samplers 0..3, blend, depth-stencil). The module starts from the engine's
//     dirty state and must set every stage it uses itself.
//   * It must not read and write the same resource: color_tex is bound as RTV on entry; unbind with
//     OMSetRenderTargets(0,...) before any SRV use of color_srv or depth_srv, and copy colour first.
//   * Linear HDR R11G11B10_FLOAT: no alpha, no negatives. Write finite, non-negative values only.
//   * All COM pointers are borrowed for the call. The context may be recorded on any thread.
//   * Queries (timestamps) issued here resolve on the immediate context after the command list ran.
#define IW2_SCENE_DEFERRED 1u   // d3d11_context is a deferred context
typedef struct iw2_scene_frame_s {
    uint32_t struct_size;
    uint32_t flags;               // IW2_SCENE_*
    void*    d3d11_device;        // ID3D11Device*
    void*    d3d11_context;       // ID3D11DeviceContext* (maybe deferred)
    void*    color_tex;           // ID3D11Texture2D* "Frontend Color", R11G11B10_FLOAT, RTV|SRV|UAV capable
    void*    color_rtv;           // ID3D11RenderTargetView* over color_tex (host-owned)
    void*    color_srv;           // ID3D11ShaderResourceView* over color_tex (host-owned)
    void*    depth_tex;           // ID3D11Texture2D* "Frontend Depth" (R32G8X24_TYPELESS)
    void*    depth_srv;           // SRV R32_FLOAT_X8X24_TYPELESS: hardware depth, plane 0
    void*    stencil_srv;         // SRV X32_TYPELESS_G8X24_UINT: stencil, .g (optional)
    void*    linear_z_srv;        // SRV R32_FLOAT "Frontend FloatZ Full" (optional, may not be filled yet)
    uint32_t width;
    uint32_t height;
    uint32_t color_format;        // DXGI_FORMAT of color_tex
    uint32_t trigger_pool_index;  // pool index of the target whose bind triggered the injection
    iw2_render_frame_t frame;     // camera, timing and sizes; backbuffer_* and depth_* are null here
    // Optional ABI v2 tail. Check struct_size before accessing these views. Pool names describe
    // the resources, not their channel semantics or whether they were written this frame.
    void*    prepass_color_srv;   // ID3D11ShaderResourceView* "Frontend Prepass Color"
    void*    albedo_srv;          // ID3D11ShaderResourceView* "Frontend Albedo"
    void*    specular_srv;        // ID3D11ShaderResourceView* "Frontend Specular"
} iw2_scene_frame_t;

// Extended scene storage. Check scene.struct_size before casting the callback
// pointer to this type. Keep sizeof(iw2_scene_frame_t) stable for v2 consumers.
typedef struct iw2_scene_world_frame_s {
    iw2_scene_frame_t scene;
    // R/G octahedral world normal remapped to [0,1], B native gloss, A SV_Position.z.
    // Negative alpha is uncovered. Accept a nonnegative alpha only when it matches depth_srv.
    void*    world_material_srv;  // Optional DXGI_FORMAT_R32G32B32A32_FLOAT material capture
} iw2_scene_world_frame_t;

typedef void (*iw2_cmd_fn)(int argc, const char** argv, void* user_data);
typedef void (*iw2_frame_fn)(float delta_seconds, uint64_t frame_index, void* user_data);
typedef void (*iw2_render_fn)(const iw2_render_frame_t* frame, void* user_data);
typedef void (*iw2_scene_fn)(const iw2_scene_frame_t* scene, void* user_data);

typedef uint64_t iw2_handle_t;
#define IW2_INVALID_HANDLE ((iw2_handle_t)0)

// Host services table passed to every module's iw2_module_init().
// Every registration tied to `module_handle` is automatically cleaned up on unload/reload/fault!
typedef struct iw2_host_api_s {
    uint32_t abi_version;
    uint32_t struct_size;

    // Logging
    void (*log)(iw2_log_level_t level, const char* module_name, const char* fmt, ...);

    // Console commands (auto-removed on module unload)
    iw2_handle_t (*register_command)(iw2_handle_t mod, const char* name, iw2_cmd_fn fn, void* user_data, const char* help);
    void         (*unregister_command)(iw2_handle_t cmd_handle);
    void         (*exec_command)(const char* cmd_line);

    // Dvars / live tunables (persisted across hot-reload by name!)
    void        (*dvar_register_float)(iw2_handle_t mod, const char* name, float def_val, float min_val, float max_val, const char* desc);
    void        (*dvar_register_int)(iw2_handle_t mod, const char* name, int32_t def_val, int32_t min_val, int32_t max_val, const char* desc);
    void        (*dvar_register_string)(iw2_handle_t mod, const char* name, const char* def_val, const char* desc);
    float       (*dvar_get_float)(const char* name, float fallback);
    int32_t     (*dvar_get_int)(const char* name, int32_t fallback);
    const char* (*dvar_get_string)(const char* name, const char* fallback);
    int         (*dvar_set_float)(const char* name, float val);
    int         (*dvar_set_int)(const char* name, int32_t val);
    int         (*dvar_set_string)(const char* name, const char* val);

    // Safe Detour / Hook Manager (MinHook-backed when available; auto-unhooked on module unload!)
    iw2_handle_t (*hook_install)(iw2_handle_t mod, void* target, void* detour, void** out_original, const char* debug_name);
    int          (*hook_remove)(iw2_handle_t hook_handle);

    // Lifecycle & Render Callbacks (SEH-protected per module!)
    iw2_handle_t (*on_frame_tick)(iw2_handle_t mod, iw2_frame_fn fn, void* user_data);
    iw2_handle_t (*on_render_pre_present)(iw2_handle_t mod, iw2_render_fn fn, void* user_data);
    iw2_handle_t (*on_render_post_present)(iw2_handle_t mod, iw2_render_fn fn, void* user_data);
    void         (*remove_callback)(iw2_handle_t cb_handle);

    // Inter-module service bus (lets modules expose & discover custom interfaces cleanly)
    int   (*service_publish)(iw2_handle_t mod, const char* service_name, uint32_t version, void* iface_ptr);
    void* (*service_query)(const char* service_name, uint32_t expected_version);

    // Paths
    const char* (*get_modules_dir)(void);
    const char* (*get_data_dir)(void);

    // ABI v2: scene-HDR injection (SEH-protected like every callback). Called on the engine's render thread.
    iw2_handle_t (*on_render_scene)(iw2_handle_t mod, iw2_scene_fn fn, void* user_data);
} iw2_host_api_t;

// Required DLL exports for every IW2 module:
//   IW2_EXPORT const iw2_module_info_t* iw2_module_query(void);
//   IW2_EXPORT int                      iw2_module_init(iw2_handle_t self, const iw2_host_api_t* host);
//   IW2_EXPORT void                     iw2_module_shutdown(void);

typedef const iw2_module_info_t* (*iw2_module_query_fn)(void);
typedef int                      (*iw2_module_init_fn)(iw2_handle_t self, const iw2_host_api_t* host);
typedef void                     (*iw2_module_shutdown_fn)(void);

#if defined(_WIN32)
  #define IW2_EXPORT __declspec(dllexport)
#else
  #define IW2_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
}
#endif
