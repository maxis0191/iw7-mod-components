#pragma once
#include "iw2_abi.h"
#include <wchar.h>

#if defined(IW2_KERNEL_STATIC)
#define IW2_KERNEL_API
#elif defined(IW2_KERNEL_BUILD)
#define IW2_KERNEL_API __declspec(dllexport)
#else
#define IW2_KERNEL_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct iw2_log_entry_s {
    uint64_t sequence;
    uint64_t timestamp_ms;
    iw2_log_level_t level;
    char module_name[64];
    char message[768];
} iw2_log_entry_t;

typedef struct iw2_module_status_s {
    uint32_t loaded;
    uint32_t reload_count;
    uint32_t fault_count;
    uint32_t last_exception;
    uintptr_t last_fault_address;
    char version[64];
} iw2_module_status_t;

typedef struct iw2_kernel_counts_s {
    size_t loaded_modules;
    size_t commands;
    size_t callbacks;
    size_t services;
    size_t hooks;
} iw2_kernel_counts_t;

typedef void (*iw2_log_sink_fn)(const iw2_log_entry_t*, void*);
typedef void (*iw2_dvar_visitor_fn)(const char*, const char*, void*);

IW2_KERNEL_API int iw2_kernel_start(const wchar_t* modules_dir, const wchar_t* data_dir);
IW2_KERNEL_API int iw2_kernel_stop(void);
IW2_KERNEL_API const iw2_host_api_t* iw2_kernel_get_api(void);
IW2_KERNEL_API void iw2_kernel_set_log_sink(iw2_log_sink_fn sink, void* user);
IW2_KERNEL_API size_t iw2_kernel_read_logs(uint64_t after, iw2_log_entry_t* entries, size_t capacity);
IW2_KERNEL_API int iw2_kernel_command(const char* line);
IW2_KERNEL_API void iw2_kernel_tick(float delta_seconds, uint64_t frame_index);
IW2_KERNEL_API void iw2_kernel_render_pre(const iw2_render_frame_t* frame);
IW2_KERNEL_API void iw2_kernel_render_post(const iw2_render_frame_t* frame);
// ABI v2: scene-HDR injection. iw2_kernel_scene_callbacks() is the number of registered scene callbacks.
IW2_KERNEL_API size_t iw2_kernel_scene_callbacks(void);
IW2_KERNEL_API void iw2_kernel_render_scene(const iw2_scene_frame_t* scene);
IW2_KERNEL_API size_t iw2_kernel_poll_hot_reload(void);
IW2_KERNEL_API int iw2_kernel_module_status(const char* name, iw2_module_status_t* status);
IW2_KERNEL_API iw2_kernel_counts_t iw2_kernel_counts(void);
IW2_KERNEL_API void iw2_kernel_visit_dvars(const char* prefix, iw2_dvar_visitor_fn visitor, void* user);
// 1 = written, 0 = unknown name, -1 = invalid value.
IW2_KERNEL_API int iw2_kernel_set_dvar_text(const char* name, const char* value);
// Optional native bridge export. A null destination queries the required
// capacity. With a destination, returns bytes written or zero to use stock.
IW2_KERNEL_API size_t iw2_kernel_patch_world_shader(const void* shader, size_t size, void* destination, size_t capacity);

#ifdef __cplusplus
}
#endif
