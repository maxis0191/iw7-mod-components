#include <std_include.hpp>

#include "loader/component_loader.hpp"
#include "component/command.hpp"
#include "component/console/console.hpp"
#include "component/directx.hpp"
#include "component/dvars.hpp"
#include "component/scheduler.hpp"
#include "game/game.hpp"

#include <DirectXMath.h>
#include <d3d11_1.h>
#include <utils/hook.hpp>
#include <utils/nt.hpp>
#include <wrl/client.h>
#include "iw2_kernel_host.h"
#include "iw2_dx11_state.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <deque>
#include <fstream>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <thread>
#include <vector>
#if __has_include("paris_debugger.hpp")
#include "paris_debugger.hpp"
#endif

#ifdef PARIS_DEBUGGER_PRESENT_LISTENER
namespace paris_see
{
    void set_before_capture(void (*fn)(IDXGISwapChain*));
}
#endif

namespace iw2_bridge
{
    namespace
    {
        namespace fs = std::filesystem;
        using Microsoft::WRL::ComPtr;
        using namespace DirectX;
        using Clock = std::chrono::steady_clock;
        using Present = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
        using SetTargets = void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT,
            ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);

        using SetTargetsAndUavs = void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT,
            ID3D11RenderTargetView* const*, ID3D11DepthStencilView*, UINT, UINT,
            ID3D11UnorderedAccessView* const*, const UINT*);
        using CreatePixelShader = HRESULT (STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T,
            ID3D11ClassLinkage*, ID3D11PixelShader**);

        // These globals are per-build and match gui::get_swap_chain in this client.
        constexpr uintptr_t active_window_address = 0x148B1BE34;
        constexpr uintptr_t swap_chains_address = 0x148B1BE48;
        constexpr size_t present_slot = 8;
        constexpr size_t om_set_targets_slot = 33;
        constexpr size_t om_set_targets_and_uavs_slot = 34;
        constexpr size_t create_pixel_shader_slot = 15;
        // The second world-view matrix finalization in the engine's scene setup.
        constexpr uintptr_t world_view_call = 0x140E35A69;
        constexpr uintptr_t finalize_view_address = 0x140E3BF40;
        constexpr std::array<unsigned char, 5> world_view_call_bytes{0xE8, 0xD2, 0x64, 0, 0};
        std::array<unsigned char, 5> installed_world_view_call{};
        bool camera_hook_installed{};
        // The same GfxImage pool and scene resource verified in docs/SEE.md.
        constexpr uintptr_t render_target_pool = 0x149B3F248;
        constexpr size_t render_target_stride = 288;
        constexpr int render_target_count = 2048;
        constexpr char scene_depth_name[] = "Frontend Depth";
        constexpr float default_near = 3.9375f;
        constexpr float legacy_effect_range = 12000.0f;
        constexpr float radians_to_degrees = 180.0f / XM_PI;

        struct Camera
        {
            XMFLOAT4X4 relative_view;
            XMFLOAT4X4 projection;
            XMFLOAT3 origin;
        };

        // Only fields consumed at the verified call site. The renderer puts the
        // origin outside the camera-relative matrices in its view parameter block.
        struct WorldView
        {
            XMFLOAT4X4 view;
            XMFLOAT4X4 projection;
            float unused[32];
            XMFLOAT3 origin;
        };

        static_assert(offsetof(WorldView, projection) == 0x40);
        static_assert(offsetof(WorldView, origin) == 0x100);

        struct Kernel
        {
            HMODULE image{};
            decltype(&iw2_kernel_start) start{};
            decltype(&iw2_kernel_stop) stop{};
            decltype(&iw2_kernel_command) command{};
            decltype(&iw2_kernel_tick) tick{};
            decltype(&iw2_kernel_render_pre) pre{};
            decltype(&iw2_kernel_render_post) post{};
            decltype(&iw2_kernel_render_scene) scene{};
            decltype(&iw2_kernel_scene_callbacks) scene_callbacks{};
            decltype(&iw2_kernel_poll_hot_reload) poll{};
            decltype(&iw2_kernel_module_status) module_status{};
            decltype(&iw2_kernel_read_logs) logs{};
            decltype(&iw2_kernel_visit_dvars) visit_dvars{};
            decltype(&iw2_kernel_set_dvar_text) set_dvar{};
            decltype(&iw2_kernel_patch_world_shader) patch_world_shader{};
        };

        Kernel kernel;
        fs::path kernel_shadow;
        std::recursive_mutex state_mutex;
        bool active{};
        bool material_hooks{};
        std::atomic<bool> material_enabled{};
        std::atomic<decltype(&D3D11CreateDevice)> original_create_device{};
        std::atomic<ID3D11Device*> material_device{};
        std::mutex material_rewriter_mutex;
        decltype(&iw2_kernel_patch_world_shader) material_rewriter{};
        struct ShaderOriginal
        {
            void** slot;
            CreatePixelShader create;
        };
        std::array<ShaderOriginal, 8> shader_originals{};
        std::atomic<size_t> shader_original_count{};
        std::atomic<uint64_t> material_shaders{}, material_indexed{}, material_instanced{}, material_candidates{}, material_world_draws{},
            material_clears{}, material_draws{}, material_frames{};
        // material_shaders counts companion creations; material_unique counts distinct input digests among them.
        std::atomic<uint64_t> material_unique{};
        std::mutex material_digest_mutex;
        std::unordered_set<uint64_t> material_digests;
        constexpr GUID material_companion{0x0f938132, 0x343b, 0x467d, {0xb6, 0xd4, 0x37, 0xb5, 0xca, 0x82, 0xa2, 0x5d}};
        IDXGISwapChain* active_chain{};
        std::optional<Camera> pending_camera;
        std::atomic<ID3D11DeviceContext*> depth_context{};
        ComPtr<ID3D11DepthStencilView> bound_scene_view;
        ComPtr<ID3D11Texture2D> bound_scene_depth;
        ID3D11Texture2D* scene_resource{};
        int scene_pool_index{109};
        bool looked_for_scene{};
        UINT backbuffer_width{}, backbuffer_height{};
        std::atomic<bool> captured_scene{};
        // Lock-free mirrors of the scene-binding state, written only with state_mutex held (publish_scene_binding),
        // read without it by the OM hooks to skip the lock when scene_binding_changed could not do anything.
        std::atomic<ID3D11DepthStencilView*> bound_view_mirror{};
        std::atomic<bool> scene_binding_idle{};
        // Odd while the Present path is between its start and reset_depth_frame: the mirrors still describe the
        // previous frame there, so the lock-free skip must not trust them (review of eaa238a, Sonnet 43).
        std::atomic<unsigned> present_generation{};

        struct DepthStatus
        {
            uint64_t frame{};
            DXGI_FORMAT format{};
            DXGI_FORMAT srv_format{};
            UINT width{}, height{}, samples{};
            bool valid{};
            bool live_camera{};
        };

        DepthStatus depth_status;
        DepthStatus pending_depth_status;
        uint64_t frame_index{};
        uint64_t log_cursor{};
        Clock::time_point first_frame;
        Clock::time_point previous_frame;
        thread_local bool inside_present{};
        std::queue<std::string> pending_commands;
        Clock::time_point next_poll;
        std::optional<fs::path> autoload_directory;

        struct Patch
        {
            void* original;
            void* replacement;
        };

        // Preserve the original pointer for an invocation already entering a stub during teardown.
        std::map<void**, Patch> patches;

        void** slot(void* object, size_t index)
        {
            return *reinterpret_cast<void***>(object) + index;
        }

        bool exchange_slot(void** address, void* expected, void* replacement)
        {
            DWORD old_protection;
            if (!VirtualProtect(address, sizeof(*address), PAGE_READWRITE, &old_protection))
                return false;
            const auto prior = InterlockedCompareExchangePointer(address, replacement, expected);
            DWORD ignored;
            if (!VirtualProtect(address, sizeof(*address), old_protection, &ignored))
                OutputDebugStringA("[IW2] Could not restore vtable page protection\n");
            return prior == expected;
        }

        bool patch_slot(void** address, void* replacement)
        {
            const auto it = patches.find(address);
            if (it != patches.end())
                return *address == it->second.replacement;
            const Patch patch{*address, replacement};
            const auto inserted = patches.emplace(address, patch).first;
            if (!exchange_slot(address, patch.original, patch.replacement))
            {
                patches.erase(inserted);
                return false;
            }
            return true;
        }

        HRESULT STDMETHODCALLTYPE create_material_shader(ID3D11Device* device, const void* shader, SIZE_T length,
            ID3D11ClassLinkage* linkage, ID3D11PixelShader** output)
        {
            const auto* address = slot(device, create_pixel_shader_slot);
            const auto end = shader_originals.begin() + shader_original_count.load(std::memory_order_acquire);
            const auto hook = std::find_if(shader_originals.begin(), end,
                [address](const ShaderOriginal& entry) { return entry.slot == address; });
            if (hook == end)
                return E_UNEXPECTED;
            const auto original = hook->create;
            const auto result = original(device, shader, length, linkage, output);
            if (FAILED(result) || !output || !*output || linkage || device != material_device.load())
                return result;

            std::vector<std::byte> replacement;
            Clock::duration rewrite_time{};
            {
                // Shader creation can run on a zone worker while the renderer waits on the
                // driver. The rewriter lock protects the kernel DLL without taking state_mutex
                // or entering D3D while held.
                std::lock_guard lock(material_rewriter_mutex);
                if (material_rewriter)
                {
                    if (const auto size = material_rewriter(shader, length, nullptr, 0))
                    {
                        const auto began = Clock::now();
                        try
                        {
                            replacement.resize(size);
                            replacement.resize(material_rewriter(shader, length, replacement.data(), size));
                        }
                        catch (const std::bad_alloc&)
                        {
                            replacement.clear();
                        }
                        rewrite_time = Clock::now() - began;
                    }
                }
            }
            if (!replacement.empty())
            {
                ComPtr<ID3D11PixelShader> companion;
                const auto began = Clock::now();
                const auto created = original(device, replacement.data(), replacement.size(), nullptr, companion.GetAddressOf());
                const auto create_time = Clock::now() - began;
                if (SUCCEEDED(created) &&
                    SUCCEEDED((*output)->SetPrivateDataInterface(material_companion, companion.Get())))
                {
                    material_shaders.fetch_add(1, std::memory_order_relaxed);
                    // FNV-1a over the input bytecode; the first creation of each digest is logged once.
                    uint64_t digest = 1469598103934665603ull;
                    for (SIZE_T i = 0; i < length; ++i)
                        digest = (digest ^ static_cast<const unsigned char*>(shader)[i]) * 1099511628211ull;
                    bool first;
                    {
                        std::lock_guard digest_lock(material_digest_mutex);
                        first = material_digests.insert(digest).second;
                    }
                    if (first)
                    {
                        material_unique.fetch_add(1, std::memory_order_relaxed);
                        console::info("[IW2/material] companion shader created digest=%016llx input=%zu bytes (%zu bytes, rewrite_us=%lld create_us=%lld)\n",
                            static_cast<unsigned long long>(digest), static_cast<size_t>(length), replacement.size(),
                            std::chrono::duration_cast<std::chrono::microseconds>(rewrite_time).count(),
                            std::chrono::duration_cast<std::chrono::microseconds>(create_time).count());
                    }
                }
                else
                    console::warn("[IW2/material] Driver refused the pavement companion or its association\n");
            }
            return result;
        }

        void patch_material_device(ID3D11Device* device)
        {
            if (!device)
                return;
            auto** address = slot(device, create_pixel_shader_slot);
            const auto count = shader_original_count.load();
            const auto end = shader_originals.begin() + count;
            if (std::none_of(shader_originals.begin(), end,
                [address](const ShaderOriginal& entry) { return entry.slot == address; }))
            {
                if (count == shader_originals.size())
                {
                    console::warn("[IW2/material] No slot for another D3D11 device class\n");
                    return;
                }
                shader_originals[count] = {address, reinterpret_cast<CreatePixelShader>(*address)};
                shader_original_count.store(count + 1, std::memory_order_release);
            }
            material_device.store(device);
            if (!patch_slot(address, reinterpret_cast<void*>(&create_material_shader)))
                console::warn("[IW2/material] Could not intercept CreatePixelShader\n");
        }

        HRESULT WINAPI create_material_device(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE software,
            UINT flags, const D3D_FEATURE_LEVEL* levels, UINT num_levels, UINT sdk, ID3D11Device** device,
            D3D_FEATURE_LEVEL* feature, ID3D11DeviceContext** context)
        {
            const auto result = original_create_device.load(std::memory_order_acquire)(
                adapter, type, software, flags, levels, num_levels, sdk, device, feature, context);
            if (SUCCEEDED(result) && device && *device && *device == dx::device)
            {
                std::lock_guard lock(state_mutex);
                if (active)
                    patch_material_device(*device);
            }
            return result;
        }

        // Use the stock import's name table even when its address already
        // points to the native directx stub (the normal IW7-mod setup).
        void** find_device_import()
        {
            const utils::nt::library host{reinterpret_cast<HMODULE>(game::base_address)};
            const auto* header = host.get_optional_header();
            if (!header)
                return nullptr;
            auto* base = host.get_ptr();
            const size_t size = header->SizeOfImage;
            const auto in_image = [size](size_t offset, size_t count)
            { return offset < size && count <= size - offset; };
            const auto& dir = header->DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (!dir.VirtualAddress || !in_image(dir.VirtualAddress, dir.Size))
                return nullptr;
            const auto* imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
            constexpr char library[] = "d3d11.dll";
            constexpr char symbol[] = "D3D11CreateDevice";
            for (size_t i = 0; i < dir.Size / sizeof(*imports) && imports[i].Name; ++i)
            {
                const auto& item = imports[i];
                if (!in_image(item.Name, sizeof(library)) ||
                    _strnicmp(reinterpret_cast<const char*>(base + item.Name), library, sizeof(library)) != 0 ||
                    !item.OriginalFirstThunk || !item.FirstThunk)
                    continue;
                for (size_t lookup = item.OriginalFirstThunk, address = item.FirstThunk;
                    in_image(lookup, sizeof(IMAGE_THUNK_DATA64)) && in_image(address, sizeof(void*));
                    lookup += sizeof(IMAGE_THUNK_DATA64), address += sizeof(void*))
                {
                    const auto name = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + lookup)->u1.AddressOfData;
                    if (!name)
                        break;
                    constexpr size_t offset = offsetof(IMAGE_IMPORT_BY_NAME, Name);
                    if (!IMAGE_SNAP_BY_ORDINAL64(name) && in_image(name, offset + sizeof(symbol)) &&
                        std::memcmp(base + name + offset, symbol, sizeof(symbol)) == 0)
                        return reinterpret_cast<void**>(base + address);
                }
            }
            return nullptr;
        }

        IDXGISwapChain* get_swap_chain()
        {
            const auto index = *reinterpret_cast<const int*>(active_window_address);
            return index < 0 ? nullptr : reinterpret_cast<IDXGISwapChain**>(swap_chains_address)[12 * index];
        }

        struct DepthFormats
        {
            DXGI_FORMAT resource;
            DXGI_FORMAT shader;
        };

        DepthFormats depth_formats(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_D16_UNORM:
            case DXGI_FORMAT_R16_TYPELESS:
                return {DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM};
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
            case DXGI_FORMAT_R24G8_TYPELESS:
                return {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS};
            case DXGI_FORMAT_D32_FLOAT:
            case DXGI_FORMAT_R32_TYPELESS:
                return {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT};
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            case DXGI_FORMAT_R32G8X24_TYPELESS:
                return {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS};
            default:
                return {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN};
            }
        }

        ComPtr<ID3D11Texture2D> depth_copy;
        ComPtr<ID3D11ShaderResourceView> depth_view;
        D3D11_TEXTURE2D_DESC depth_copy_desc{};


        // ---- Scene-HDR injection (ABI v2) --------------------------------------------------------------
        // IW7 renders the lit scene into "Frontend Color" (R11G11B10_FLOAT) with "Frontend Depth". Before any
        // post-processing reads it, the first RTV bind of a post target (default list below) triggers one
        // injection into THAT context (immediate or deferred), right before the engine's own bind call.
        // The cp_zmb 1080p pool names and the pass order: iw2/docs/HDR-INJECTION.md.
        constexpr char default_triggers[] = "Resolved Scene;MBlur Scene Color;Tonemap Scene Mip 0;Postfx color";
        constexpr char color_target_name[] = "Frontend Color";
        constexpr char floatz_target_name[] = "Frontend FloatZ Full";
        enum SceneInput { PrepassColor, Albedo, Specular };
        struct SceneInputTarget
        {
            const char* name;
            int hint;
            DXGI_FORMAT storage, view;
        };
        constexpr std::array scene_inputs{
            SceneInputTarget{"Frontend Prepass Color", 111, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM},
            SceneInputTarget{"Frontend Albedo", 130, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM},
            SceneInputTarget{"Frontend Specular", 131, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT},
        };

        struct Trigger
        {
            ID3D11Resource* resource{};
            int pool_index{};
            std::string name;
        };

        // Immutable once published. The hook reads it through an atomic shared_ptr.
        struct Targets
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11Texture2D> color, depth, floatz;
            ComPtr<ID3D11RenderTargetView> color_rtv;
            ComPtr<ID3D11ShaderResourceView> color_srv, depth_srv, stencil_srv, floatz_srv;
            std::array<ComPtr<ID3D11Texture2D>, scene_inputs.size()> input_textures;
            std::array<ComPtr<ID3D11ShaderResourceView>, scene_inputs.size()> input_srvs;
            std::vector<Trigger> triggers;
            int color_index{-1}, depth_index{-1};
            UINT width{}, height{};
            DXGI_FORMAT color_format{};
            ComPtr<ID3D11RenderTargetView> material_rtv;
            ComPtr<ID3D11ShaderResourceView> material_srv;
            ComPtr<ID3D11BlendState> material_blend;
            mutable std::atomic<uint64_t> material_clear_epoch{}, material_draw_epoch{};
        };

        std::atomic<std::shared_ptr<const Targets>> targets_snapshot;
        std::atomic<bool> hdr_enabled{};                     // a scene callback exists and iw2_hdr_inject is 1
        std::atomic<bool> hdr_switch{true};                  // iw2_hdr_inject
        std::atomic<ID3D11DeviceContext*> hdr_armed_context{};
        std::atomic<int> hdr_inflight{};
        std::atomic<uint64_t> hdr_present_epoch{1};
        std::atomic<uint64_t> hdr_attempt_epoch{};
        const auto hdr_clock_origin = Clock::now();
        std::mutex trigger_mutex;
        std::string trigger_text = default_triggers;
        std::atomic<bool> targets_dirty{true};
        uint64_t targets_checked_frame{};
        thread_local bool injecting{};

        struct CameraSample
        {
            Camera camera;
            uint64_t epoch, serial;
            DWORD thread;
        };
        std::mutex camera_mutex;
        // FIFO of finalized world cameras (oldest first). The scene trigger consumes the oldest one that
        // is not newer than its own epoch and not older than camera_max_age epochs.
        constexpr size_t camera_queue_size = 4;
        constexpr uint64_t camera_max_age = 2;
        std::deque<CameraSample> hdr_cameras;
        std::atomic<uint64_t> hdr_queue_depth_sum{}, hdr_queue_depth_max{}, hdr_queue_stale{}, hdr_queue_overflow{},
            hdr_cam_ahead{}, hdr_cam_rejected{};
        float hdr_epoch_fov_x{}, hdr_epoch_fov_y{};
        uint64_t hdr_epoch_fov_epoch{};

        struct HdrStats
        {
            std::atomic<uint64_t> binds{}, scene_binds{}, triggers{}, trigger_unarmed{}, injections{},
                no_camera{}, no_targets{}, immediate_injections{}, deferred_injections{}, cameras{},
                duplicate_triggers{}, extra_views{}, om_samples{}, om_ns{}, bridge_scene_ns{}, module_scene_ns{},
                om_calls{}, om_locked{}, om_lock_ns{}, om_bind_ns{};
        } hdr_stats;
        std::mutex last_mutex;
        std::string last_trigger;
        uint64_t last_injection_thread{};
        bool last_injection_deferred{};
        void* immediate_vtable{};
        void* deferred_vtable{};

        // Per-vtable original entry points for OMSetRenderTargets / ...AndUnorderedAccessViews. Immutable
        // after publication so the hook finds its original without a lock.
        struct Originals
        {
            void** vtable{};
            void* om{};
            void* om_uav{};
        };
        std::array<Originals, 8> originals;
        std::atomic<size_t> original_count{};

        const Originals* find_originals(void* context)
        {
            auto** table = *reinterpret_cast<void***>(context);
            const auto count = original_count.load(std::memory_order_acquire);
            for (size_t i = 0; i < count; ++i)
                if (originals[i].vtable == table)
                    return &originals[i];
            return nullptr;
        }

        // Trace of render-target binds, to settle the injection point from the live game.
        std::atomic<int> trace_budget{};
        std::mutex trace_mutex;
        std::vector<std::string> trace_lines;
        std::unordered_map<ID3D11Resource*, std::string> trace_names;
        std::atomic<uint64_t> trace_seq{};

        void trace_camera(const char* event, const CameraSample& view, uint64_t frame)
        {
            if (trace_budget.load(std::memory_order_relaxed) <= 0)
                return;
            char line[256];
            std::snprintf(line, sizeof(line),
                "%s epoch=%llu view=%llu view_epoch=%llu view_thr=%lu thr=%lu eye=(%.2f,%.2f,%.2f) forward=(%.4f,%.4f,%.4f)",
                event, static_cast<unsigned long long>(frame), static_cast<unsigned long long>(view.serial),
                static_cast<unsigned long long>(view.epoch), view.thread, GetCurrentThreadId(),
                view.camera.origin.x, view.camera.origin.y, view.camera.origin.z,
                view.camera.relative_view._13, view.camera.relative_view._23, view.camera.relative_view._33);
            std::lock_guard lock(trace_mutex);
            trace_lines.emplace_back(line);
        }

        struct Frame
        {
            iw2_render_frame_t abi{};
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D12Device> device12;
            ComPtr<ID3D12CommandQueue> queue12;
            ComPtr<ID3D11Texture2D> backbuffer;
            ComPtr<ID3D11RenderTargetView> target;
            ComPtr<ID3D11Texture2D> depth;
            ComPtr<ID3D11ShaderResourceView> depth_srv;
        };

        // Caller holds state_mutex. Idle means scene_binding_changed would change nothing for any `next`: no bound
        // depth to snapshot, and the scene depth lookup already ran and found nothing.
        void publish_scene_binding()
        {
            bound_view_mirror.store(bound_scene_view.Get(), std::memory_order_release);
            scene_binding_idle.store(!bound_scene_depth && looked_for_scene && !scene_resource, std::memory_order_release);
        }

        void reset_depth_frame()
        {
            bound_scene_view.Reset();
            bound_scene_depth.Reset();
            scene_resource = nullptr;
            looked_for_scene = false;
            captured_scene = false;
            pending_depth_status = {};
            publish_scene_binding();
        }

        bool in_game()
        {
            return game::CL_IsGameClientActive(0) && !game::Com_FrontEndScene_IsActive() && *game::g_world;
        }

        void trace_camera_note(const char* event, uint64_t epoch, const WorldView* view, size_t depth, const char* why)
        {
            if (trace_budget.load(std::memory_order_relaxed) <= 0)
                return;
            char line[320];
            std::snprintf(line, sizeof(line),
                "%s epoch=%llu thr=%lu depth=%zu p11=%.4f p22=%.4f eye=(%.2f,%.2f,%.2f) %s",
                event, static_cast<unsigned long long>(epoch), GetCurrentThreadId(), depth,
                view ? view->projection._11 : 0.f, view ? view->projection._22 : 0.f,
                view ? view->origin.x : 0.f, view ? view->origin.y : 0.f, view ? view->origin.z : 0.f, why);
            std::lock_guard lock(trace_mutex);
            trace_lines.emplace_back(line);
        }

        void finalize_world_view(WorldView* view)
        {
            reinterpret_cast<void(*)(WorldView*)>(finalize_view_address)(view);
            if (!view || !in_game())
                return;

            const auto& p = view->projection;
            if (p._34 != 1.0f || p._44 != 0.0f ||
                !std::isfinite(p._11) || !std::isfinite(p._22) || !std::isfinite(p._43) ||
                !(p._11 > 0.0f && p._22 > 0.0f && p._43 > 0.0f && p._33 <= 0.0f) ||
                !std::isfinite(view->origin.x) || !std::isfinite(view->origin.y) || !std::isfinite(view->origin.z) ||
                XMMatrixIsNaN(XMLoadFloat4x4(&view->view)) || XMMatrixIsInfinite(XMLoadFloat4x4(&view->view)))
                return;

            const Camera camera{view->view, p, view->origin};
            if (hdr_enabled.load(std::memory_order_relaxed))
            {
                std::lock_guard camera_lock(camera_mutex);
                const auto epoch = hdr_present_epoch.load(std::memory_order_relaxed);
                // A second finalize in the same epoch is a second main view only when it matches the
                // first view's projection (scope, portal and mirror views use another one).
                bool accept = true;
                const char* why = "";
                if (hdr_epoch_fov_epoch == epoch)
                {
                    const auto close = [](float a, float b) { return std::fabs(a - b) <= 0.02f * std::fabs(b); };
                    if (!close(p._11, hdr_epoch_fov_x) || !close(p._22, hdr_epoch_fov_y))
                    {
                        accept = false;
                        why = "rejected: projection differs from first view of epoch";
                    }
                }
                else
                {
                    hdr_epoch_fov_epoch = epoch;
                    hdr_epoch_fov_x = p._11;
                    hdr_epoch_fov_y = p._22;
                }
                if (accept)
                {
                    const auto serial = hdr_stats.cameras.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (hdr_cameras.size() >= camera_queue_size)
                    {
                        hdr_cameras.pop_front();
                        hdr_queue_overflow.fetch_add(1, std::memory_order_relaxed);
                    }
                    const bool extra = !hdr_cameras.empty() && hdr_cameras.back().epoch == epoch;
                    if (extra)
                        hdr_stats.extra_views.fetch_add(1, std::memory_order_relaxed);
                    hdr_cameras.push_back(CameraSample{camera, epoch, serial, GetCurrentThreadId()});
                    trace_camera(extra ? "WORLD VIEW (2nd in epoch, queued)" : "WORLD VIEW", hdr_cameras.back(), epoch);
                    trace_camera_note("QUEUE push", epoch, view, hdr_cameras.size(), extra ? "extra" : "first");
                }
                else
                {
                    hdr_cam_rejected.fetch_add(1, std::memory_order_relaxed);
                    trace_camera_note("EXTRA VIEW", epoch, view, hdr_cameras.size(), why);
                }
            }

            std::lock_guard lock(state_mutex);
            // Take the first complete perspective world view since the preceding Present.
            // Reflection/cubemap helpers use other call sites to finalize matrices.
            if (active && !pending_camera)
                pending_camera = camera;
        }

        void store_matrix(float (&destination)[16], FXMMATRIX value)
        {
            XMFLOAT4X4 row_major;
            XMStoreFloat4x4(&row_major, value);
            std::memcpy(destination, &row_major, sizeof(row_major));
        }

        void fill_camera(iw2_render_frame_t& frame, const std::optional<Camera>& camera)
        {
            // IW7's relative view rotates into +X right, +Y up, +Z forward.
            // Convert its frame-origin-relative transform to a world transform.
            const auto fallback_view = XMMatrixSet(0, 0, 1, 0, -1, 0, 0, 0,
                0, 1, 0, 0, 0, 0, 0, 1);
            const auto aspect = static_cast<float>(frame.width) / std::max(1u, frame.height);
            const float cotangent = 1 / std::tan(XM_PI / 6);
            const auto fallback_proj = XMMatrixSet(cotangent / aspect, 0, 0, 0, 0, cotangent, 0, 0,
                0, 0, 0, 1, 0, 0, default_near, 0);
            const auto origin = camera ? camera->origin : XMFLOAT3{};
            const auto relative_view = camera ? XMLoadFloat4x4(&camera->relative_view) : fallback_view;
            const auto projection = camera ? XMLoadFloat4x4(&camera->projection) : fallback_proj;
            const auto view = XMMatrixTranslation(-origin.x, -origin.y, -origin.z) * relative_view;
            const auto forward = XMVector3Normalize(XMMatrixTranspose(relative_view).r[2]);
            const auto left = XMVectorNegate(XMMatrixTranspose(relative_view).r[0]);
            XMFLOAT3 direction;
            XMStoreFloat3(&direction, forward);
            const float horizontal = std::hypot(direction.x, direction.y);
            const float yaw = std::atan2(direction.y, direction.x);
            const auto level_left = XMVectorSet(-std::sin(yaw), std::cos(yaw), 0, 0);
            const auto level_up = XMVector3Cross(forward, level_left);

            frame.camera_valid = camera.has_value();
            frame.camera_pos[0] = origin.x;
            frame.camera_pos[1] = origin.y;
            frame.camera_pos[2] = origin.z;
            frame.camera_forward[0] = direction.x;
            frame.camera_forward[1] = direction.y;
            frame.camera_forward[2] = direction.z;
            frame.camera_angles[0] = std::atan2(-direction.z, horizontal) * radians_to_degrees;
            frame.camera_angles[1] = yaw * radians_to_degrees;
            frame.camera_angles[2] = std::atan2(XMVectorGetX(XMVector3Dot(left, level_up)),
                XMVectorGetX(XMVector3Dot(left, level_left))) * radians_to_degrees;
            frame.fov_y_deg = camera ? 2 * std::atan(1 / camera->projection._22) * radians_to_degrees : 60.0f;
            // z/w = (_33 * viewZ + _43) / viewZ. Reverse Z maps near to 1, far to 0.
            frame.near_plane = frame.near_z = camera ?
                camera->projection._43 / (1.0f - camera->projection._33) : default_near;
            frame.far_z = camera && camera->projection._33 < 0 ?
                -camera->projection._43 / camera->projection._33 : 0;
            frame.far_plane = frame.far_z > 0 ? frame.far_z :
                std::max(legacy_effect_range, 2 * frame.near_z);
            store_matrix(frame.view, view);
            store_matrix(frame.proj, projection);
            store_matrix(frame.inv_proj, XMMatrixInverse(nullptr, projection));
            store_matrix(frame.inv_view_proj, XMMatrixInverse(nullptr, view * projection));
        }

        bool readable(const void* ptr, size_t size)
        {
            MEMORY_BASIC_INFORMATION memory{};
            if (!ptr || !VirtualQuery(ptr, &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
                (memory.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
                return false;
            const auto offset = reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(memory.BaseAddress);
            return size <= memory.RegionSize - offset;
        }

        ID3D11Texture2D* scene_at(int index)
        {
            const auto* image = reinterpret_cast<const game::GfxImage*>(render_target_pool + render_target_stride * index);
            if (!image->name || !image->texture.map || !readable(image->name, 1) ||
                !readable(image->texture.map, sizeof(void*)))
                return nullptr;
            char lower_name[64]{};
            const size_t n = strnlen(image->name, sizeof(lower_name) - 1);
            for (size_t i = 0; i < n; ++i)
                lower_name[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(image->name[i])));
            if (std::strstr(lower_name, "frontend depth") == nullptr)
                return nullptr;
            auto* resource = reinterpret_cast<ID3D11Resource*>(image->texture.map);
            D3D11_RESOURCE_DIMENSION dim{};
            resource->GetType(&dim);
            if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
                return nullptr;
            return static_cast<ID3D11Texture2D*>(resource);
        }

        ID3D11Texture2D* find_scene_depth(UINT target_w = 0, UINT target_h = 0)
        {
            if (looked_for_scene)
                return scene_resource;
            looked_for_scene = true;
            if (!in_game())
                return nullptr;
            if (auto* cached = scene_at(scene_pool_index))
                return scene_resource = cached;
            ID3D11Texture2D* fallback = nullptr;
            for (int index = 0; index < render_target_count; ++index)
            {
                if (auto* candidate = scene_at(index))
                {
                    scene_pool_index = index;
                    return scene_resource = candidate;
                }
                if (!fallback && target_w > 0 && target_h > 0)
                {
                    const auto* image = reinterpret_cast<const game::GfxImage*>(render_target_pool + render_target_stride * index);
                    if (!image->name || !image->texture.map || !readable(image->name, 1) ||
                        !readable(image->texture.map, sizeof(void*)))
                        continue;
                    auto* resource = reinterpret_cast<ID3D11Resource*>(image->texture.map);
                    D3D11_RESOURCE_DIMENSION dim{};
                    resource->GetType(&dim);
                    if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
                        continue;
                    auto* tex = static_cast<ID3D11Texture2D*>(resource);
                    D3D11_TEXTURE2D_DESC d{};
                    tex->GetDesc(&d);
                    if ((d.BindFlags & D3D11_BIND_DEPTH_STENCIL) && d.Width == target_w && d.Height == target_h &&
                        d.ArraySize == 1 && d.SampleDesc.Count == 1 && depth_formats(d.Format).shader != DXGI_FORMAT_UNKNOWN)
                        fallback = tex;
                }
            }
            return scene_resource = fallback;
        }

        void snapshot_scene(ID3D11DeviceContext* context)
        {
            if (captured_scene || !bound_scene_depth)
                return;

            D3D11_TEXTURE2D_DESC desc{};
            bound_scene_depth->GetDesc(&desc);
            const auto formats = depth_formats(desc.Format);
            pending_depth_status = {0, desc.Format, formats.shader, desc.Width, desc.Height, desc.SampleDesc.Count};
            if (desc.Width != backbuffer_width || desc.Height != backbuffer_height ||
                desc.ArraySize != 1 || desc.MipLevels != 1 || formats.shader == DXGI_FORMAT_UNKNOWN)
                return;

            ComPtr<ID3D11Device> device;
            context->GetDevice(device.GetAddressOf());
            if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_1)
                return;

            // Copy whole depth/stencil resources with matching sample count and format family.
            // The destination is exclusively shader-readable and can outlive later clears.
            const auto& cached = depth_copy_desc;
            if (!depth_view || cached.Width != desc.Width || cached.Height != desc.Height ||
                cached.Format != formats.resource || cached.SampleDesc.Count != desc.SampleDesc.Count ||
                cached.SampleDesc.Quality != desc.SampleDesc.Quality)
            {
                desc.Format = formats.resource;
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                desc.CPUAccessFlags = 0;
                desc.MiscFlags = 0;

                depth_view.Reset();
                depth_copy.Reset();
                if (FAILED(device->CreateTexture2D(&desc, nullptr, depth_copy.GetAddressOf())))
                    return;

                D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
                srv.Format = formats.shader;
                srv.ViewDimension = desc.SampleDesc.Count == 1 ?
                    D3D11_SRV_DIMENSION_TEXTURE2D : D3D11_SRV_DIMENSION_TEXTURE2DMS;
                if (desc.SampleDesc.Count == 1)
                    srv.Texture2D.MipLevels = 1;
                if (FAILED(device->CreateShaderResourceView(depth_copy.Get(), &srv, depth_view.GetAddressOf())))
                    return;
                depth_copy_desc = desc;
            }
            context->CopyResource(depth_copy.Get(), bound_scene_depth.Get());
            captured_scene = true;
        }

        void scene_binding_changed(ID3D11DeviceContext* context, ID3D11DepthStencilView* next)
        {
            if (!active || inside_present || captured_scene || context != depth_context ||
                bound_scene_view.Get() == next)
                return;

            struct Publish
            {
                ~Publish() { publish_scene_binding(); }
            } publish;
            // The application has just left its primary scene DSV. Keep the first
            // copy before a later post-process, HUD binding or clear can replace it.
            snapshot_scene(context);
            bound_scene_view.Reset();
            bound_scene_depth.Reset();
            if (captured_scene || !next)
                return;

            auto* scene = find_scene_depth();
            if (!scene)
                return;
            ComPtr<ID3D11Resource> resource;
            next->GetResource(resource.GetAddressOf());
            if (resource.Get() != static_cast<ID3D11Resource*>(scene))
                return;
            bound_scene_view = next;
            bound_scene_depth = scene;
        }

        void refresh_swap_chain_extent(IDXGISwapChain* chain)
        {
            ComPtr<ID3D11Texture2D> backbuffer;
            D3D11_TEXTURE2D_DESC desc{};
            if (chain && SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(backbuffer.GetAddressOf()))))
                backbuffer->GetDesc(&desc);
            backbuffer_width = desc.Width;
            backbuffer_height = desc.Height;
        }

        bool fill_frame(Frame& frame, IDXGISwapChain* chain)
        {
            if (FAILED(chain->GetDevice(IID_PPV_ARGS(frame.device.GetAddressOf()))) ||
                frame.device.Get() != dx::device ||
                FAILED(chain->GetBuffer(0, IID_PPV_ARGS(frame.backbuffer.GetAddressOf()))))
                return false;

            frame.device->GetImmediateContext(frame.context.GetAddressOf());
            frame.device12 = dx::d3d12Device;
            frame.queue12 = dx::d3d12CommandQueue;
            D3D11_TEXTURE2D_DESC desc{};
            frame.backbuffer->GetDesc(&desc);
            // A DXGI_PRESENT_TEST call never enters fill_frame.
            frame.device->CreateRenderTargetView(frame.backbuffer.Get(), nullptr, frame.target.GetAddressOf());

            auto& out = frame.abi;
            out.d3d11_device = frame.device.Get();
            out.d3d11_context = frame.context.Get();
            out.dxgi_swapchain = chain;
            out.backbuffer_tex = frame.backbuffer.Get();
            out.backbuffer_rtv = frame.target.Get();
            out.d3d12_device = frame.device12.Get();
            out.d3d12_queue = frame.queue12.Get();
            out.width = desc.Width;
            out.height = desc.Height;
            if (!captured_scene)
            {
                backbuffer_width = desc.Width;
                backbuffer_height = desc.Height;
                if (auto* direct_scene = find_scene_depth(desc.Width, desc.Height))
                {
                    bound_scene_depth = direct_scene;
                    snapshot_scene(frame.context.Get());
                }
                publish_scene_binding();
            }
            if (captured_scene && depth_copy_desc.Width == out.width && depth_copy_desc.Height == out.height)
            {
                frame.depth = depth_copy;
                frame.depth_srv = depth_view;
                out.depth_tex = frame.depth.Get();
                out.depth_srv = frame.depth_srv.Get();
            }
            return true;
        }

        void STDMETHODCALLTYPE om_set_targets(ID3D11DeviceContext* context, UINT count,
            ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth);
        void STDMETHODCALLTYPE om_set_targets_and_uavs(ID3D11DeviceContext* context, UINT count,
            ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth, UINT uav_start,
            UINT uav_count, ID3D11UnorderedAccessView* const* uavs, const UINT* initial_counts);

        // ---- pool lookup -----------------------------------------------------------------------------
        bool pool_entry_readable(const game::GfxImage* image)
        {
            return image->name && image->texture.map && readable(image->name, 1) &&
                readable(image->texture.map, sizeof(void*));
        }

        int pool_find(std::string_view wanted, int hint, ID3D11Texture2D** out)
        {
            const auto matches = [&](int index) -> ID3D11Texture2D* {
                const auto* image = reinterpret_cast<const game::GfxImage*>(render_target_pool + render_target_stride * index);
                if (!pool_entry_readable(image))
                    return nullptr;
                const size_t n = strnlen(image->name, 63);
                if (n != wanted.size() || _strnicmp(image->name, wanted.data(), n) != 0)
                    return nullptr;
                auto* resource = reinterpret_cast<ID3D11Resource*>(image->texture.map);
                D3D11_RESOURCE_DIMENSION dim{};
                resource->GetType(&dim);
                return dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D ? static_cast<ID3D11Texture2D*>(resource) : nullptr;
            };
            if (hint >= 0 && hint < render_target_count)
                if (auto* hit = matches(hint))
                {
                    *out = hit;
                    return hint;
                }
            for (int index = 0; index < render_target_count; ++index)
                if (auto* hit = matches(index))
                {
                    *out = hit;
                    return index;
                }
            return -1;
        }

        std::vector<std::string> split_triggers(const std::string& text)
        {
            std::vector<std::string> names;
            size_t start = 0;
            while (start <= text.size())
            {
                auto end = text.find(';', start);
                if (end == std::string::npos)
                    end = text.size();
                auto name = text.substr(start, end - start);
                while (!name.empty() && name.front() == ' ') name.erase(name.begin());
                while (!name.empty() && name.back() == ' ') name.pop_back();
                if (!name.empty())
                    names.push_back(std::move(name));
                start = end + 1;
            }
            return names;
        }

        void create_material_target(Targets& targets, const D3D11_TEXTURE2D_DESC& color)
        {
            const auto began = Clock::now();
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = color.Width;
            desc.Height = color.Height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            desc.SampleDesc = color.SampleDesc;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> texture;
            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11ShaderResourceView> srv;
            D3D11_BLEND_DESC blend{};
            blend.IndependentBlendEnable = TRUE;
            for (auto& target : blend.RenderTarget)
            {
                target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
                target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_ZERO;
                target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            }
            blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            blend.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            if (FAILED(targets.device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf())) ||
                FAILED(targets.device->CreateRenderTargetView(texture.Get(), nullptr, rtv.GetAddressOf())) ||
                FAILED(targets.device->CreateShaderResourceView(texture.Get(), nullptr, srv.GetAddressOf())) ||
                FAILED(targets.device->CreateBlendState(&blend, targets.material_blend.GetAddressOf())))
            {
                console::warn("[IW2/material] Could not create normal/gloss capture target\n");
                return;
            }
            constexpr GUID field_name{0x429b8c22, 0x9188, 0x4b0c, {0x87, 0x42, 0xac, 0xb0, 0xbf, 0x85, 0xc2, 0x00}};
            constexpr char label[] = "IW2 World Material";
            texture->SetPrivateData(field_name, sizeof(label) - 1, label);
            console::info("[IW2/material] capture target %ux%u created (create_us=%lld)\n", color.Width, color.Height,
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - began).count());
            targets.material_rtv = std::move(rtv);
            targets.material_srv = std::move(srv);
        }

        // Called from the renderer pipeline loop. Builds the immutable target snapshot (views over the
        // engine's own textures) when the pool changed: map load, resolution change, device reset.
        void refresh_targets()
        {
            if (!hdr_enabled.load() || !dx::device || !in_game())
            {
                if (targets_snapshot.load())
                {
                    targets_snapshot.store({});
                    hdr_armed_context = nullptr;
                    targets_dirty = true;
                }
                return;
            }
            if (!targets_dirty.load() && frame_index - targets_checked_frame < 20)
                return;
            targets_checked_frame = frame_index;
            const auto previous = targets_snapshot.load();
            ID3D11Texture2D *color{}, *depth{}, *floatz{};
            const int color_index = pool_find(color_target_name, previous ? previous->color_index : 110, &color);
            const int depth_index = pool_find(scene_depth_name, previous ? previous->depth_index : 109, &depth);
            if (color_index < 0 || depth_index < 0)
            {
                targets_snapshot.store(std::shared_ptr<const Targets>());
                return;
            }
            std::string text;
            {
                std::lock_guard lock(trigger_mutex);
                text = trigger_text;
            }
            std::vector<Trigger> triggers;
            for (const auto& name : split_triggers(text))
            {
                ID3D11Texture2D* texture{};
                const int index = pool_find(name, -1, &texture);
                if (index >= 0)
                    triggers.push_back({texture, index, name});
            }
            pool_find(floatz_target_name, -1, &floatz);

            std::array<ID3D11Texture2D*, scene_inputs.size()> input_textures{};
            for (size_t i = 0; i < scene_inputs.size(); ++i)
                pool_find(scene_inputs[i].name, scene_inputs[i].hint, &input_textures[i]);

            if (previous && previous->color.Get() == color && previous->depth.Get() == depth &&
                previous->floatz.Get() == floatz && previous->triggers.size() == triggers.size() &&
                std::equal(input_textures.begin(), input_textures.end(), previous->input_textures.begin(),
                    [](const auto* a, const auto& b) { return a == b.Get(); }) &&
                std::equal(triggers.begin(), triggers.end(), previous->triggers.begin(),
                    [](const Trigger& a, const Trigger& b) { return a.resource == b.resource; }))
            {
                targets_dirty = false;
                return;
            }

            auto next = std::make_shared<Targets>();
            next->device = dx::device;
            next->color = color;
            next->depth = depth;
            next->floatz = floatz;
            D3D11_TEXTURE2D_DESC cd{}, dd{};
            color->GetDesc(&cd);
            depth->GetDesc(&dd);
            // The module needs a single-sample R11G11B10 colour and a typeless D32S8 whose depth plane is readable.
            if (cd.Format != DXGI_FORMAT_R11G11B10_FLOAT || cd.SampleDesc.Count != 1 || cd.ArraySize != 1 ||
                !(cd.BindFlags & D3D11_BIND_RENDER_TARGET) || !(cd.BindFlags & D3D11_BIND_SHADER_RESOURCE) ||
                dd.Format != DXGI_FORMAT_R32G8X24_TYPELESS || !(dd.BindFlags & D3D11_BIND_SHADER_RESOURCE) ||
                dd.SampleDesc.Count != 1 || dd.Width != cd.Width || dd.Height != cd.Height)
            {
                console::warn("[IW2] HDR scene targets unsuitable: colour fmt %u bind %x, depth fmt %u bind %x\n",
                    static_cast<unsigned>(cd.Format), cd.BindFlags, static_cast<unsigned>(dd.Format), dd.BindFlags);
                targets_snapshot.store(std::shared_ptr<const Targets>());
                targets_dirty = false;
                return;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srv.Texture2D.MipLevels = 1;
            srv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            const bool ok = SUCCEEDED(dx::device->CreateRenderTargetView(color, nullptr, next->color_rtv.GetAddressOf())) &&
                SUCCEEDED(dx::device->CreateShaderResourceView(color, nullptr, next->color_srv.GetAddressOf())) &&
                SUCCEEDED(dx::device->CreateShaderResourceView(depth, &srv, next->depth_srv.GetAddressOf()));
            srv.Format = DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
            dx::device->CreateShaderResourceView(depth, &srv, next->stencil_srv.GetAddressOf());   // optional
            if (floatz)
            {
                D3D11_TEXTURE2D_DESC fd{};
                floatz->GetDesc(&fd);
                if ((fd.BindFlags & D3D11_BIND_SHADER_RESOURCE) && fd.Format == DXGI_FORMAT_R32_TYPELESS)
                {
                    srv.Format = DXGI_FORMAT_R32_FLOAT;
                    dx::device->CreateShaderResourceView(floatz, &srv, next->floatz_srv.GetAddressOf());   // optional
                }
            }
            if (!ok)
            {
                console::warn("[IW2] Could not create views over the HDR scene targets\n");
                targets_snapshot.store(std::shared_ptr<const Targets>());
                targets_dirty = false;
                return;
            }
            for (size_t i = 0; i < scene_inputs.size(); ++i)
            {
                auto* input = input_textures[i];
                next->input_textures[i] = input;
                if (!input)
                    continue;
                D3D11_TEXTURE2D_DESC desc{};
                input->GetDesc(&desc);
                const auto& candidate = scene_inputs[i];
                if ((desc.Format != candidate.storage && desc.Format != candidate.view) ||
                    desc.Width != cd.Width || desc.Height != cd.Height || desc.ArraySize != 1 ||
                    desc.SampleDesc.Count != 1 || !(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE))
                    continue;
                srv.Format = candidate.view;
                dx::device->CreateShaderResourceView(input, &srv, next->input_srvs[i].GetAddressOf());
            }
            next->triggers = std::move(triggers);
            next->color_index = color_index;
            next->depth_index = depth_index;
            next->width = cd.Width;
            next->height = cd.Height;
            next->color_format = cd.Format;
            if (material_hooks)
                create_material_target(*next, cd);
            targets_snapshot.store(std::shared_ptr<const Targets>(std::move(next)));
            targets_dirty = false;
        }

        // ---- injection -------------------------------------------------------------------------------
        std::string trace_name(ID3D11Resource* resource)
        {
            if (!resource)
                return "-";
            std::lock_guard lock(trace_mutex);
            const auto it = trace_names.find(resource);
            if (it != trace_names.end())
                return it->second;
            char text[32];
            std::snprintf(text, sizeof(text), "?%p", static_cast<void*>(resource));
            return text;
        }

        void trace_event(ID3D11DeviceContext* context, UINT count, ID3D11Resource* rtv0, ID3D11Resource* dsv,
            const char* event)
        {
            const auto budget = trace_budget.fetch_sub(1);
            if (budget <= 0)
            {
                trace_budget = 0;
                return;
            }
            char line[320];
            std::snprintf(line, sizeof(line), "#%llu epoch=%llu thr=%lu ctx=%p %s n=%u rtv0=%s dsv=%s%s%s",
                static_cast<unsigned long long>(trace_seq.fetch_add(1)),
                static_cast<unsigned long long>(hdr_present_epoch.load(std::memory_order_relaxed)), GetCurrentThreadId(),
                static_cast<void*>(context),
                context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED ? "DEFERRED" : "IMMEDIATE", count,
                trace_name(rtv0).c_str(), trace_name(dsv).c_str(), *event ? " ** " : "", event);
            std::lock_guard lock(trace_mutex);
            trace_lines.emplace_back(line);
        }

        uint64_t nanoseconds(Clock::duration elapsed)
        {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
        }

        void inject_scene(ID3D11DeviceContext* context, const Targets& targets, const Trigger& trigger, uint64_t epoch)
        {
            const auto begin = Clock::now();
            std::optional<CameraSample> view;
            {
                std::lock_guard lock(camera_mutex);
                const auto depth = hdr_cameras.size();
                hdr_queue_depth_sum.fetch_add(depth, std::memory_order_relaxed);
                if (depth > hdr_queue_depth_max.load(std::memory_order_relaxed))
                    hdr_queue_depth_max.store(depth, std::memory_order_relaxed);
                if (hdr_present_epoch.load() == epoch)
                {
                    // Cameras older than camera_max_age epochs are stale: drop, never use.
                    while (!hdr_cameras.empty() && hdr_cameras.front().epoch + camera_max_age < epoch)
                    {
                        hdr_cameras.pop_front();
                        hdr_queue_stale.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (!hdr_cameras.empty() && hdr_cameras.front().epoch <= epoch)
                    {
                        view = hdr_cameras.front();
                        hdr_cameras.pop_front();
                        if (view->epoch != epoch)
                            hdr_cam_ahead.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                if (!view)
                {
                    char why[96];
                    std::snprintf(why, sizeof(why), "front_epoch=%llu cur=%llu",
                        static_cast<unsigned long long>(hdr_cameras.empty() ? 0 : hdr_cameras.front().epoch),
                        static_cast<unsigned long long>(hdr_present_epoch.load()));
                    trace_camera_note("NO CAMERA", epoch, nullptr, depth, why);
                }
            }
            if (!view)
            {
                hdr_stats.no_camera.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            trace_camera("INJECT VIEW", *view, epoch);
            hdr_inflight.fetch_add(1);
            if (!hdr_enabled.load())
            {
                hdr_inflight.fetch_sub(1);
                return;
            }
            const bool deferred = context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED;
            iw2_scene_world_frame_t world{};
            auto& scene = world.scene;
            scene.struct_size = sizeof(world);
            scene.flags = deferred ? IW2_SCENE_DEFERRED : 0u;
            scene.d3d11_device = targets.device.Get();
            scene.d3d11_context = context;
            scene.color_tex = targets.color.Get();
            scene.color_rtv = targets.color_rtv.Get();
            scene.color_srv = targets.color_srv.Get();
            scene.depth_tex = targets.depth.Get();
            scene.depth_srv = targets.depth_srv.Get();
            scene.stencil_srv = targets.stencil_srv.Get();
            scene.linear_z_srv = targets.floatz_srv.Get();
            scene.prepass_color_srv = targets.input_srvs[PrepassColor].Get();
            scene.albedo_srv = targets.input_srvs[Albedo].Get();
            scene.specular_srv = targets.input_srvs[Specular].Get();
            if (material_enabled.load(std::memory_order_relaxed) &&
                targets.material_clear_epoch.load(std::memory_order_relaxed) == epoch &&
                targets.material_draw_epoch.load(std::memory_order_relaxed) == epoch)
            {
                world.world_material_srv = targets.material_srv.Get();
                material_frames.fetch_add(1, std::memory_order_relaxed);
            }
            scene.width = targets.width;
            scene.height = targets.height;
            scene.color_format = targets.color_format;
            scene.trigger_pool_index = static_cast<uint32_t>(trigger.pool_index);
            scene.frame.d3d11_device = targets.device.Get();
            scene.frame.d3d11_context = context;
            scene.frame.width = targets.width;
            scene.frame.height = targets.height;
            scene.frame.frame_index = epoch;
            scene.frame.elapsed_seconds = std::chrono::duration<float>(begin - hdr_clock_origin).count();
            fill_camera(scene.frame, view->camera);

            injecting = true;
            Clock::time_point module_begin, module_end;
            {
                iw2::Dx11StateBlock state;
                state.capture(context);
                module_begin = Clock::now();
                kernel.scene(&scene);
                module_end = Clock::now();
                state.restore(context);
            }
            injecting = false;
            hdr_inflight.fetch_sub(1);
            hdr_stats.injections.fetch_add(1, std::memory_order_relaxed);
            (deferred ? hdr_stats.deferred_injections : hdr_stats.immediate_injections).fetch_add(1);
            {
                std::lock_guard lock(last_mutex);
                last_trigger = trigger.name;
                last_injection_thread = GetCurrentThreadId();
                last_injection_deferred = deferred;
            }
            hdr_stats.bridge_scene_ns.fetch_add(
                nanoseconds((module_begin - begin) + (Clock::now() - module_end)), std::memory_order_relaxed);
            hdr_stats.module_scene_ns.fetch_add(nanoseconds(module_end - module_begin), std::memory_order_relaxed);
        }

        // Returns whether the attempt has its own CPU timing bucket.
        bool hdr_bind(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* views,
            ID3D11DepthStencilView* depth)
        {
            if (injecting || count == 0 || count == D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL ||
                !views || !views[0] || !hdr_enabled.load(std::memory_order_relaxed))
                return false;
            const auto targets = targets_snapshot.load();
            const bool tracing = trace_budget.load(std::memory_order_relaxed) > 0;
            if (!targets)
            {
                if (tracing)
                {
                    ComPtr<ID3D11Resource> r0;
                    views[0]->GetResource(r0.GetAddressOf());
                    trace_event(context, count, r0.Get(), nullptr, "no-targets");
                }
                hdr_stats.no_targets.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            hdr_stats.binds.fetch_add(1, std::memory_order_relaxed);
            ComPtr<ID3D11Resource> color;
            views[0]->GetResource(color.GetAddressOf());
            const char* event = "";
            if (color.Get() == static_cast<ID3D11Resource*>(targets->color.Get()))
            {
                bool with_depth = false;
                if (depth)
                {
                    ComPtr<ID3D11Resource> z;
                    depth->GetResource(z.GetAddressOf());
                    with_depth = z.Get() == static_cast<ID3D11Resource*>(targets->depth.Get());
                }
                if (with_depth)
                {
                    hdr_armed_context.store(context, std::memory_order_relaxed);
                    hdr_stats.scene_binds.fetch_add(1, std::memory_order_relaxed);
                    event = "ARM (Frontend Color + Frontend Depth)";
                }
            }
            else
            {
                for (const auto& trigger : targets->triggers)
                {
                    if (color.Get() != trigger.resource)
                        continue;
                    hdr_stats.triggers.fetch_add(1, std::memory_order_relaxed);
                    auto* armed = context;
                    if (hdr_armed_context.compare_exchange_strong(armed, nullptr))
                    {
                        const auto epoch = hdr_present_epoch.load(std::memory_order_relaxed);
                        // Resolved Scene and MBlur both follow an arm on the same display frame.
                        auto last_epoch = hdr_attempt_epoch.load(std::memory_order_relaxed);
                        if (last_epoch >= epoch || !hdr_attempt_epoch.compare_exchange_strong(last_epoch, epoch))
                        {
                            hdr_stats.duplicate_triggers.fetch_add(1, std::memory_order_relaxed);
                            event = "duplicate scene trigger";
                            break;
                        }
                        inject_scene(context, *targets, trigger, epoch);
                        if (tracing)
                            trace_event(context, count, color.Get(), nullptr, ("TRY before " + trigger.name).c_str());
                        return true;
                    }
                    hdr_stats.trigger_unarmed.fetch_add(1, std::memory_order_relaxed);
                    event = "trigger bind, not armed";
                    break;
                }
            }
            if (tracing)
            {
                ComPtr<ID3D11Resource> z;
                if (depth)
                    depth->GetResource(z.GetAddressOf());
                trace_event(context, count, color.Get(), z.Get(), event);
            }
            return false;
        }

        // Sample 1 in 31 outer OM hooks per thread, excluding the original driver call and scene
        // dispatch. CPU-side wall time includes waiting for locks.
        struct OmTiming
        {
            static constexpr unsigned stride = 31;
            static bool sample()
            {
                static thread_local unsigned phase{};
                if (injecting)
                    return false;
                const auto n = ++phase;
                // Hooked-call count outside injection, flushed per thread every 1024 calls (under-counts below 1024 per thread).
                if ((n & 1023) == 0)
                    hdr_stats.om_calls.fetch_add(1024, std::memory_order_relaxed);
                return n % stride == 0;
            }
            Clock::time_point start = sample() ? Clock::now() : Clock::time_point{};
            Clock::duration before{};
            Clock::duration lock_wait{};
            bool separate_scene{};

            // Scene-depth bookkeeping after the original call. Skips state_mutex when scene_binding_changed
            // provably returns without effect: inside_present (thread local), idle state, or the DSV already bound.
            // The mirrors can only be stale relative to a writer holding state_mutex, which is the same outcome as
            // this call having run just before that writer; scene_binding_changed re-checks under the lock.
            void scene_binding(ID3D11DeviceContext* context, ID3D11DepthStencilView* depth)
            {
                if (inside_present)
                    return;
                if (const auto generation = present_generation.load(); !(generation & 1) &&
                    (scene_binding_idle.load() || bound_view_mirror.load() == depth) &&
                    present_generation.load() == generation)
                    return;
                const bool sampled = start.time_since_epoch().count() != 0;
                const auto waited = sampled ? Clock::now() : Clock::time_point{};
                std::lock_guard lock(state_mutex);
                if (sampled)
                    lock_wait += Clock::now() - waited;
                hdr_stats.om_locked.fetch_add(1, std::memory_order_relaxed);
                scene_binding_changed(context, depth);
            }

            void stop_before_original(bool scene_attempt)
            {
                if (!start.time_since_epoch().count())
                    return;
                before = Clock::now() - start;
                separate_scene = scene_attempt;
            }
            void resume_after_original()
            {
                if (start.time_since_epoch().count())
                    start = Clock::now();
            }
            void finish() const
            {
                if (!start.time_since_epoch().count() || separate_scene)
                    return;
                hdr_stats.om_ns.fetch_add(nanoseconds(before + (Clock::now() - start)), std::memory_order_relaxed);
                hdr_stats.om_bind_ns.fetch_add(nanoseconds(before), std::memory_order_relaxed);
                hdr_stats.om_lock_ns.fetch_add(nanoseconds(lock_wait), std::memory_order_relaxed);
                hdr_stats.om_samples.fetch_add(1, std::memory_order_relaxed);
            }
        };

        bool opaque_material_state(ID3D11BlendState* stock)
        {
            if (!stock)
                return false;
            D3D11_BLEND_DESC desc{};
            stock->GetDesc(&desc);
            if (desc.AlphaToCoverageEnable || !desc.IndependentBlendEnable || desc.RenderTarget[0].BlendEnable ||
                desc.RenderTarget[0].RenderTargetWriteMask != D3D11_COLOR_WRITE_ENABLE_ALL ||
                desc.RenderTarget[1].RenderTargetWriteMask != 0)
                return false;
            ComPtr<ID3D11BlendState1> extended;
            if (SUCCEEDED(stock->QueryInterface(IID_PPV_ARGS(extended.GetAddressOf()))))
            {
                D3D11_BLEND_DESC1 desc1{};
                extended->GetDesc1(&desc1);
                if (desc1.RenderTarget[0].LogicOpEnable)
                    return false;
            }
            return true;
        }

        template <class Record>
        bool draw_material(ID3D11DeviceContext* context, Record&& record)
        {
            if (injecting || !material_enabled.load(std::memory_order_relaxed) ||
                !hdr_enabled.load(std::memory_order_relaxed) || !material_shaders.load(std::memory_order_relaxed))
                return false;
            const auto targets = targets_snapshot.load();
            const auto epoch = hdr_present_epoch.load(std::memory_order_relaxed);
            if (!targets || !targets->material_rtv)
                return false;

            ComPtr<ID3D11PixelShader> shader;
            context->PSGetShader(shader.GetAddressOf(), nullptr, nullptr);
            if (!shader)
                return false;
            ComPtr<IUnknown> companion;
            UINT bytes = sizeof(IUnknown*);
            if (FAILED(shader->GetPrivateData(material_companion, &bytes, companion.GetAddressOf())))
                return false;
            ComPtr<ID3D11PixelShader> replacement;
            if (FAILED(companion.As(&replacement)))
                return false;
            material_candidates.fetch_add(1, std::memory_order_relaxed);

            // Pre-existing single-target world draw only. The scope lasts one
            // draw so stock shaders that export o1, later draws, and command-list
            // resets cannot write to our target or inherit our state.
            constexpr UINT slots = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
            ID3D11RenderTargetView* raw[slots]{};
            ComPtr<ID3D11DepthStencilView> depth;
            context->OMGetRenderTargets(slots, raw, depth.GetAddressOf());
            ComPtr<ID3D11RenderTargetView> color;
            color.Attach(raw[0]);
            bool additional_targets = false;
            for (UINT i = 1; i < slots; ++i)
            {
                if (raw[i])
                {
                    additional_targets = true;
                    raw[i]->Release();
                }
            }
            if (!color || !depth || additional_targets)
                return false;
            ComPtr<ID3D11Resource> color_texture, depth_texture;
            color->GetResource(color_texture.GetAddressOf());
            depth->GetResource(depth_texture.GetAddressOf());
            if (color_texture.Get() != static_cast<ID3D11Resource*>(targets->color.Get()) ||
                depth_texture.Get() != static_cast<ID3D11Resource*>(targets->depth.Get()))
                return false;
            material_world_draws.fetch_add(1, std::memory_order_relaxed);
            D3D11_RENDER_TARGET_VIEW_DESC color_view_desc{};
            D3D11_DEPTH_STENCIL_VIEW_DESC depth_view_desc{};
            color->GetDesc(&color_view_desc);
            depth->GetDesc(&depth_view_desc);
            if (color_view_desc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || color_view_desc.Texture2D.MipSlice != 0 ||
                depth_view_desc.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D || depth_view_desc.Texture2D.MipSlice != 0)
                return false;

            ComPtr<ID3D11UnorderedAccessView> slot_one;
            context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 1, 1, slot_one.GetAddressOf());
            if (slot_one)
                return false;
            ComPtr<ID3D11DepthStencilState> z_state;
            UINT stencil{};
            context->OMGetDepthStencilState(z_state.GetAddressOf(), &stencil);
            if (!z_state)
                return false;
            D3D11_DEPTH_STENCIL_DESC depth_state{};
            z_state->GetDesc(&depth_state);
            if (!depth_state.DepthEnable || depth_state.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO ||
                (depth_state.DepthFunc != D3D11_COMPARISON_GREATER_EQUAL && depth_state.DepthFunc != D3D11_COMPARISON_EQUAL))
                return false;
            ComPtr<ID3D11BlendState> blend;
            FLOAT factors[4]{};
            UINT sample_mask{};
            context->OMGetBlendState(blend.GetAddressOf(), factors, &sample_mask);
            if (!opaque_material_state(blend.Get()))
                return false;

            // The first eligible draw initializes the side target on the same command stream.
            // The world depth view need not receive a ClearDepthStencilView for this frame.
            if (targets->material_clear_epoch.exchange(epoch, std::memory_order_relaxed) != epoch)
            {
                constexpr FLOAT invalid[]{0, 0, 0, -1};
                context->ClearRenderTargetView(targets->material_rtv.Get(), invalid);
                material_clears.fetch_add(1, std::memory_order_relaxed);
            }
            ID3D11RenderTargetView* views[]{color.Get(), targets->material_rtv.Get()};
            const auto* original = find_originals(context);
            const auto set_targets = reinterpret_cast<SetTargetsAndUavs>(
                original ? original->om_uav : *slot(context, om_set_targets_and_uavs_slot));
            set_targets(context, 2, views, depth.Get(), 2, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
            context->OMSetBlendState(targets->material_blend.Get(), factors, sample_mask);
            context->PSSetShader(replacement.Get(), nullptr, 0);
            record();
            context->PSSetShader(shader.Get(), nullptr, 0);
            context->OMSetBlendState(blend.Get(), factors, sample_mask);
            set_targets(context, 1, views, depth.Get(), 1, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
            targets->material_draw_epoch.store(epoch, std::memory_order_relaxed);
            material_draws.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        void material_draw_indexed(ID3D11DeviceContext* context, UINT count, UINT start, INT base)
        {
            material_indexed.fetch_add(1, std::memory_order_relaxed);
            const auto record = [&] { context->DrawIndexed(count, start, base); };
            if (!draw_material(context, record))
                record();
        }

        void material_draw_instanced(ID3D11DeviceContext* context, UINT count, UINT instances,
            UINT start, INT base, UINT first_instance)
        {
            material_instanced.fetch_add(1, std::memory_order_relaxed);
            const auto record = [&] { context->DrawIndexedInstanced(count, instances, start, base, first_instance); };
            if (!draw_material(context, record))
                record();
        }

        template <size_t Size>
        struct DrawCall
        {
            uintptr_t address;
            const std::array<unsigned char, Size> stock;
            std::array<unsigned char, Size> installed{};
            bool patched{};

            bool matches() const
            {
                const auto* site = reinterpret_cast<const unsigned char*>(address);
                return readable(site, Size) && std::equal(stock.begin(), stock.end(), site);
            }

            void install(void* callback)
            {
                utils::hook::call(address, callback);
                utils::hook::nop(address + 5, Size - 5);
                std::copy_n(reinterpret_cast<const unsigned char*>(address), Size, installed.begin());
                patched = true;
            }

            void restore() const
            {
                if (patched && std::equal(installed.begin(), installed.end(), reinterpret_cast<const unsigned char*>(address)))
                    utils::hook::copy(address, stock.data(), Size);
            }
        };

        // The driver's live context vtable replaces the indexed draw slots
        // after startup. Intercept IW7's post-constant-flush dispatch instead.
        DrawCall<11> indexed_call{0x140E43394, {0x44, 0x8B, 0x4F, 0x08, 0x44, 0x8B, 0x47, 0x04, 0xFF, 0x50, 0x60}};
        DrawCall<6> instanced_call{0x140E43418, {0xFF, 0x90, 0xA0, 0x00, 0x00, 0x00}};

        bool install_material_draws()
        {
            if (!indexed_call.matches() || !instanced_call.matches())
            {
                console::warn("[IW2/material] Indexed dispatch sites differ from the native pin\n");
                return false;
            }
            const auto indexed_shim = utils::hook::assemble([](utils::hook::assembler& a)
            {
                using namespace asmjit::x86;
                a.mov(r9d, dword_ptr(rdi, 8));
                a.mov(r8d, dword_ptr(rdi, 4));
                a.mov(rax, reinterpret_cast<uint64_t>(&material_draw_indexed));
                a.jmp(rax);
            });
            indexed_call.install(indexed_shim);
            instanced_call.install(reinterpret_cast<void*>(&material_draw_instanced));
            return true;
        }

        // Patch the OM binds of the vtable `object` belongs to. Immediate and deferred contexts have different
        // vtables on this runtime (measured by the module test), so each is patched on its own.
        bool patch_om_vtable(void* object)
        {
            if (!object || find_originals(object))
                return true;
            const auto count = original_count.load();
            if (count >= originals.size())
                return false;
            auto** table = *reinterpret_cast<void***>(object);
            const Originals entry{table, table[om_set_targets_slot], table[om_set_targets_and_uavs_slot]};
            if (!patch_slot(slot(object, om_set_targets_slot), reinterpret_cast<void*>(&om_set_targets)) ||
                !patch_slot(slot(object, om_set_targets_and_uavs_slot), reinterpret_cast<void*>(&om_set_targets_and_uavs)))
                return false;
            originals[count] = entry;
            original_count.store(count + 1, std::memory_order_release);
            return true;
        }

        void STDMETHODCALLTYPE om_set_targets(ID3D11DeviceContext* context, UINT count,
            ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth)
        {
            OmTiming timing;
            const auto* known = find_originals(context);
            if (!known)
            {
                // A context whose vtable was never registered cannot reach here: the slot is only patched through
                // patch_om_vtable. Stay safe if a teardown race removed the entry.
                std::lock_guard lock(state_mutex);
                reinterpret_cast<SetTargets>(patches.at(slot(context, om_set_targets_slot)).original)(
                    context, count, targets, depth);
                return;
            }
            timing.stop_before_original(hdr_bind(context, count, targets, depth));
            reinterpret_cast<SetTargets>(known->om)(context, count, targets, depth);
            timing.resume_after_original();
            // The legacy scene-depth snapshot (Present path, capture hook) only follows the immediate context.
            if (!injecting && context == depth_context && !captured_scene.load(std::memory_order_relaxed))
                timing.scene_binding(context, depth);
            timing.finish();
        }

        void STDMETHODCALLTYPE om_set_targets_and_uavs(ID3D11DeviceContext* context, UINT count,
            ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth, UINT uav_start,
            UINT uav_count, ID3D11UnorderedAccessView* const* uavs, const UINT* initial_counts)
        {
            OmTiming timing;
            const auto* known = find_originals(context);
            if (!known)
            {
                std::lock_guard lock(state_mutex);
                reinterpret_cast<SetTargetsAndUavs>(patches.at(slot(context, om_set_targets_and_uavs_slot)).original)(
                    context, count, targets, depth, uav_start, uav_count, uavs, initial_counts);
                return;
            }
            timing.stop_before_original(hdr_bind(context, count, targets, depth));
            reinterpret_cast<SetTargetsAndUavs>(known->om_uav)(
                context, count, targets, depth, uav_start, uav_count, uavs, initial_counts);
            timing.resume_after_original();
            if (!injecting && count != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL && context == depth_context &&
                !captured_scene.load(std::memory_order_relaxed))
                timing.scene_binding(context, depth);
            timing.finish();
        }

        void dispatch_commands()
        {
            while (!pending_commands.empty())
            {
                auto command = std::move(pending_commands.front());
                pending_commands.pop();
                kernel.command(command.c_str());
            }
        }

        bool rendered_before_capture{};
        Frame pre_captured_frame{};

        bool execute_pre_present_locked(IDXGISwapChain* chain, Frame& frame)
        {
            inside_present = true;
            present_generation.fetch_add(1);
            const auto now = Clock::now();
            if (!frame_index)
                first_frame = previous_frame = now;
            const auto delta = std::chrono::duration<float>(now - previous_frame).count();
            previous_frame = now;
            dispatch_commands();
            kernel.tick(delta, ++frame_index);
            if (auto* context = depth_context.load(); context && context == dx::deviceContext)
                snapshot_scene(context);
            const bool dispatch = fill_frame(frame, chain);
            auto camera = std::exchange(pending_camera, std::nullopt);
            depth_status = pending_depth_status;
            reset_depth_frame();
            present_generation.fetch_add(1);
            depth_status.frame = frame_index;
            depth_status.valid = frame.depth_srv.Get() != nullptr;
            depth_status.live_camera = camera.has_value();
            if (dispatch)
            {
                fill_camera(frame.abi, camera);
                backbuffer_width = frame.abi.width;
                backbuffer_height = frame.abi.height;
                frame.abi.delta_seconds = delta;
                frame.abi.elapsed_seconds = std::chrono::duration<float>(now - first_frame).count();
                frame.abi.frame_index = frame_index;
                kernel.pre(&frame.abi);
            }
            inside_present = false;
            return dispatch;
        }

        void on_before_capture(IDXGISwapChain* chain)
        {
            std::lock_guard lock(state_mutex);
            if (!active || inside_present || !chain || rendered_before_capture)
                return;
            if (active_chain && active_chain != chain)
                return;
            pre_captured_frame = {};
            if (execute_pre_present_locked(chain, pre_captured_frame))
                rendered_before_capture = true;
        }

        HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* chain, UINT interval, UINT flags)
        {
            Present original;
            Frame frame;
            bool dispatch{};
            {
                std::lock_guard lock(state_mutex);
                original = reinterpret_cast<Present>(patches.at(slot(chain, present_slot)).original);
                if (chain == active_chain && !(flags & DXGI_PRESENT_TEST))
                {
                    hdr_armed_context.store(nullptr, std::memory_order_relaxed);
                    // This is the real swap chain boundary. The screenshot pre-Present callback
                    // can run separately and must not advance the camera pairing.
                    const auto epoch = hdr_present_epoch.fetch_add(1);
                    if (trace_budget.load(std::memory_order_relaxed) > 0)
                    {
                        std::lock_guard trace_lock(trace_mutex);
                        trace_lines.emplace_back("---- Present epoch=" + std::to_string(epoch) + " ----");
                    }
                }
                if (rendered_before_capture && active_chain == chain && !(flags & DXGI_PRESENT_TEST))
                {
                    frame = std::move(pre_captured_frame);
                    pre_captured_frame = {};
                    rendered_before_capture = false;
                    dispatch = true;
                }
                else
                {
                    dispatch = active && !inside_present && active_chain == chain && !(flags & DXGI_PRESENT_TEST);
                    if (dispatch)
                        dispatch = execute_pre_present_locked(chain, frame);
                }
            }
            const auto result = original(chain, interval, flags);
            if (dispatch && result == S_OK)
            {
                std::lock_guard lock(state_mutex);
                if (active)
                {
                    inside_present = true;
                    kernel.post(&frame.abi);
                    inside_present = false;
                }
            }
            return result;
        }

        std::string quote_arg(std::string_view input)
        {
            std::string result = "\"";
            for (const auto byte_char : input)
            {
                if (byte_char == '\\' || byte_char == '"')
                    result += '\\';
                result += byte_char;
            }
            return result + '"';
        }

        void forward(const command::params& args, std::string line, int first)
        {
            for (int i = first; i < args.size(); ++i)
            {
                if (!line.empty())
                    line += ' ';
                line += quote_arg(args[i]);
            }
            std::lock_guard lock(state_mutex);
            if (active)
                pending_commands.push(std::move(line));
        }

        struct Mirror
        {
            game::dvar_t* dvar{};
        };

        std::map<std::string, Mirror, std::less<>> mirrors;
        thread_local bool syncing_console{};

        void write_dvar(const std::string& name, const char* value)
        {
            if (kernel.set_dvar(name.c_str(), value ? value : "") != 1)
                console::warn("[IW2] Invalid dvar value for %s\n", name.c_str());
        }

        void sync_dvar(const char* name, const char* value, void*)
        {
            auto [entry, inserted] = mirrors.try_emplace(name);
            auto& mirror = entry->second;
            if (inserted)
            {
                auto* existing = game::Dvar_FindVar(name);
                if (existing && (existing->type != game::DVAR_TYPE_STRING ||
                    !(existing->flags & game::DVAR_FLAG_EXTERNAL)))
                {
                    console::warn("[IW2] Engine dvar name already in use: %s\n", name);
                    return;
                }
                mirror.dvar = game::Dvar_RegisterString(entry->first.c_str(), value,
                    game::DVAR_FLAG_NONE, "IW2 module tunable");
                if (!mirror.dvar || mirror.dvar->type != game::DVAR_TYPE_STRING)
                    return;
                dvars::callback::on_new_value(entry->first, [dvar = mirror.dvar, key = entry->first](game::DvarValue*)
                {
                    std::lock_guard lock(state_mutex);
                    if (active && !syncing_console)
                        write_dvar(key, dvar->current.string);
                });
                // Keep values from +set or a console set issued before module registration.
                if (mirror.dvar->current.string && std::strcmp(mirror.dvar->current.string, value) != 0)
                    write_dvar(entry->first, mirror.dvar->current.string);
                return;
            }
            if (!mirror.dvar || mirror.dvar->type != game::DVAR_TYPE_STRING)
                return;
            const auto* current = mirror.dvar->current.string;
            if (!current || std::strcmp(current, value) != 0)
            {
                syncing_console = true;
                game::Dvar_SetFromStringFromSource(mirror.dvar, value, game::DVAR_SOURCE_INTERNAL);
                syncing_console = false;
            }
        }

        fs::path configured_path(const wchar_t* name, const fs::path& fallback);

        void flush_trace()
        {
            std::vector<std::string> lines;
            {
                std::lock_guard lock(trace_mutex);
                lines.swap(trace_lines);
            }
            if (lines.empty())
                return;
            std::ofstream file(configured_path(L"IW2_DATA_DIR", L"iw2/data") / "hdr_trace.txt", std::ios::app);
            for (const auto& line : lines)
            {
                console::info("[IW2/hdr] %s\n", line.c_str());
                file << line << '\n';
            }
        }

        void start_trace(int binds)
        {
            // Name every pool image once so the hook can print names without scanning.
            std::unordered_map<ID3D11Resource*, std::string> names;
            for (int index = 0; index < render_target_count; ++index)
            {
                const auto* image = reinterpret_cast<const game::GfxImage*>(render_target_pool + render_target_stride * index);
                if (!pool_entry_readable(image))
                    continue;
                char text[96];
                std::snprintf(text, sizeof(text), "%.63s[%d]", image->name, index);
                names.emplace(reinterpret_cast<ID3D11Resource*>(image->texture.map), text);
            }
            {
                std::lock_guard lock(trace_mutex);
                trace_names = std::move(names);
                trace_lines.clear();
            }
            trace_seq = 0;
            trace_budget = binds;
        }

        void print_status()
        {
            if (!active)
            {
                console::info("[IWZ local] GL PROBE name=iw2_hdr loaded=0 faults=0 injections=0 no_camera=0 duplicate_triggers=0\n");
                console::warn("[IW2] KERNEL NOT RUNNING: iw2_kernel.dll failed to start, IW2 is OFF in this process (see the earlier [IW2] warning)\n");
                return;
            }
            const auto targets = targets_snapshot.load();
            const auto injections = static_cast<unsigned long long>(hdr_stats.injections.load());
            iw2_module_status_t render_status{};
            if (kernel.module_status("iw2_render", &render_status))
            {
                console::info("[IWZ local] GL PROBE name=iw2_hdr loaded=%u faults=%u injections=%llu no_camera=%llu duplicate_triggers=%llu\n",
                    render_status.loaded, render_status.fault_count, injections,
                    static_cast<unsigned long long>(hdr_stats.no_camera.load()),
                    static_cast<unsigned long long>(hdr_stats.duplicate_triggers.load()));
                console::info("[IWZ local] GL PROBE name=iw2_scene_inputs prepass=%d albedo=%d specular=%d\n",
                    targets && targets->input_srvs[PrepassColor] ? 1 : 0,
                    targets && targets->input_srvs[Albedo] ? 1 : 0,
                    targets && targets->input_srvs[Specular] ? 1 : 0);
            }
            console::info("[IW2/hdr] enabled=%d switch=%d targets=%s armed=%d inflight=%d\n", hdr_enabled.load() ? 1 : 0,
                hdr_switch.load() ? 1 : 0, targets ? "ready" : "none",
                hdr_armed_context.load() ? 1 : 0, hdr_inflight.load());
            console::info("[IW2/hdr] binds=%llu scene_binds=%llu trigger_binds=%llu unarmed=%llu injections=%llu "
                "(immediate %llu, deferred %llu) no_camera=%llu no_targets=%llu cameras=%llu\n",
                static_cast<unsigned long long>(hdr_stats.binds.load()), static_cast<unsigned long long>(hdr_stats.scene_binds.load()),
                static_cast<unsigned long long>(hdr_stats.triggers.load()), static_cast<unsigned long long>(hdr_stats.trigger_unarmed.load()),
                injections, static_cast<unsigned long long>(hdr_stats.immediate_injections.load()),
                static_cast<unsigned long long>(hdr_stats.deferred_injections.load()), static_cast<unsigned long long>(hdr_stats.no_camera.load()),
                static_cast<unsigned long long>(hdr_stats.no_targets.load()), static_cast<unsigned long long>(hdr_stats.cameras.load()));
            console::info("[IW2/hdr] camera_queue depth_avg=%.2f depth_max=%llu consumed_ahead=%llu stale_dropped=%llu overflow=%llu rejected_views=%llu\n",
                static_cast<double>(hdr_queue_depth_sum.load()) / static_cast<double>(std::max<uint64_t>(1, hdr_stats.injections.load() + hdr_stats.no_camera.load())),
                static_cast<unsigned long long>(hdr_queue_depth_max.load()), static_cast<unsigned long long>(hdr_cam_ahead.load()),
                static_cast<unsigned long long>(hdr_queue_stale.load()), static_cast<unsigned long long>(hdr_queue_overflow.load()),
                static_cast<unsigned long long>(hdr_cam_rejected.load()));
            console::info("[IW2/hdr] epoch=%llu duplicate_triggers=%llu extra_views=%llu\n",
                static_cast<unsigned long long>(hdr_present_epoch.load()),
                static_cast<unsigned long long>(hdr_stats.duplicate_triggers.load()),
                static_cast<unsigned long long>(hdr_stats.extra_views.load()));
            console::info("[IW2/hdr] cpu om_stride=%u om_samples=%llu om_ns=%llu bridge_scene_ns=%llu module_scene_ns=%llu\n",
                OmTiming::stride, static_cast<unsigned long long>(hdr_stats.om_samples.load()),
                static_cast<unsigned long long>(hdr_stats.om_ns.load()),
                static_cast<unsigned long long>(hdr_stats.bridge_scene_ns.load()),
                static_cast<unsigned long long>(hdr_stats.module_scene_ns.load()));
            {
                const auto calls = hdr_stats.om_calls.load();
                const auto epochs = std::max<uint64_t>(1, hdr_present_epoch.load() - 1);
                console::info("[IW2/hdr] om_split om_calls=%llu calls_per_present=%.1f om_locked=%llu om_lock_ns=%llu om_bind_ns=%llu (sampled 1 in %u; om_ns - om_bind_ns - om_lock_ns = work after the original call)\n",
                    static_cast<unsigned long long>(calls), static_cast<double>(calls) / static_cast<double>(epochs),
                    static_cast<unsigned long long>(hdr_stats.om_locked.load()),
                    static_cast<unsigned long long>(hdr_stats.om_lock_ns.load()),
                    static_cast<unsigned long long>(hdr_stats.om_bind_ns.load()), OmTiming::stride);
            }
            console::info("[IW2/hdr] vtables immediate=%p deferred=%p originals=%zu\n", immediate_vtable, deferred_vtable,
                original_count.load());
            if (targets)
            {
                console::info("[IW2/hdr] Frontend Color [%d] %ux%u fmt %u, Frontend Depth [%d], FloatZ %s, stencil view %s\n",
                    targets->color_index, targets->width, targets->height, static_cast<unsigned>(targets->color_format),
                    targets->depth_index, targets->floatz_srv ? "yes" : "no", targets->stencil_srv ? "yes" : "no");
                for (const auto& trigger : targets->triggers)
                    console::info("[IW2/hdr] trigger '%s' pool index %d\n", trigger.name.c_str(), trigger.pool_index);
            }
            std::lock_guard lock(last_mutex);
            console::info("[IW2/hdr] last injection: trigger '%s' thread %llu %s\n", last_trigger.c_str(),
                static_cast<unsigned long long>(last_injection_thread), last_injection_deferred ? "deferred" : "immediate");
        }

        void main_tick()
        {
            std::lock_guard lock(state_mutex);
            if (!active)
                return;
            const bool want_hdr = hdr_switch.load() && kernel.scene_callbacks() > 0;
            if (want_hdr != hdr_enabled.load())
            {
                hdr_enabled = want_hdr;
                hdr_armed_context = nullptr;
                targets_dirty = true;
                std::lock_guard camera_lock(camera_mutex);
                hdr_cameras.clear();
            }
            flush_trace();
            kernel.visit_dvars("iw2_", sync_dvar, nullptr);
            iw2_log_entry_t entries[16];
            size_t count;
            do
            {
                count = kernel.logs(log_cursor, entries, std::size(entries));
                for (size_t i = 0; i < count; ++i)
                {
                    const auto& entry = entries[i];
                    const auto level = entry.level == IW2_LOG_ERROR ? console::print_type_error :
                        entry.level == IW2_LOG_WARN ? console::print_type_warning : console::print_type_info;
                    console::print(level, "[IW2/%s] %s\n", entry.module_name, entry.message);
                    log_cursor = entry.sequence;
                }
            }
            while (count == std::size(entries));
        }

        void autoload_modules(const fs::path& directory)
        {
            std::vector<fs::path> modules;
            std::error_code error;
            for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
            {
                std::error_code entry_error;
                const auto& path = it->path();
                if (it->is_regular_file(entry_error) && _wcsicmp(path.extension().c_str(), L".dll") == 0 &&
                    _wcsicmp(path.filename().c_str(), L"iw2_kernel.dll") != 0)
                    modules.push_back(path);
            }
            if (error)
                console::warn("[IW2] Could not enumerate modules (error %d)\n", error.value());

            std::sort(modules.begin(), modules.end(), [](const fs::path& a, const fs::path& b)
            {
                const auto order = _wcsicmp(a.filename().c_str(), b.filename().c_str());
                return order ? order < 0 : a.filename() < b.filename();
            });
            for (const auto& module : modules)
            {
                const auto utf8 = module.u8string();
                const std::string_view path(reinterpret_cast<const char*>(utf8.data()), utf8.size());
                kernel.command(("mod load " + quote_arg(path)).c_str());
            }
        }

        void install_render_hooks()
        {
            std::lock_guard lock(state_mutex);
            if (!active)
                return;

            if (autoload_directory)
            {
                autoload_modules(*autoload_directory);
                autoload_directory.reset();
            }
            dispatch_commands();

            const auto now = Clock::now();
            if (now >= next_poll)
            {
                next_poll = now + 250ms;
                kernel.poll();
            }
            auto* chain = get_swap_chain();
            if (chain && !patch_slot(slot(chain, present_slot), reinterpret_cast<void*>(&present)))
                chain = nullptr;
            auto* context = dx::deviceContext;
            if (chain != active_chain || context != depth_context)
            {
                reset_depth_frame();
                depth_view.Reset();
                depth_copy.Reset();
                active_chain = chain;
                depth_context = context;
                hdr_armed_context = nullptr;
                refresh_swap_chain_extent(chain);

                if (context)
                {
                    if (material_hooks)
                        patch_material_device(dx::device);
                    patch_om_vtable(context);
                    immediate_vtable = *reinterpret_cast<void**>(context);
                    // Deferred contexts are another class with their own vtable: patch it through a throwaway
                    // context, so every deferred context the engine made earlier or makes later is covered.
                    ComPtr<ID3D11DeviceContext> probe;
                    if (dx::device && SUCCEEDED(dx::device->CreateDeferredContext(0, probe.GetAddressOf())))
                    {
                        deferred_vtable = *reinterpret_cast<void**>(probe.Get());
                        if (!patch_om_vtable(probe.Get()))
                            console::warn("[IW2] Could not patch the deferred context vtable\n");
                        console::info("[IW2] context vtables: immediate %p, deferred %p (%s)\n", immediate_vtable,
                            deferred_vtable, immediate_vtable == deferred_vtable ? "shared" : "separate, both patched");
                    }
                    else
                        console::warn("[IW2] CreateDeferredContext probe failed; only the immediate context is hooked\n");
                    targets_dirty = true;
                }
            }
            refresh_targets();
        }

        fs::path configured_path(const wchar_t* name, const fs::path& fallback)
        {
            std::wstring value;
            if (const auto size = GetEnvironmentVariableW(name, nullptr, 0))
            {
                value.resize(size);
                const auto length = GetEnvironmentVariableW(name, value.data(), size);
                value.resize(length < size ? length : 0);
            }
            return fs::absolute(value.empty() ? fallback : fs::path(value));
        }

        void release_kernel()
        {
            if (kernel.image && !FreeLibrary(kernel.image))
            {
                console::warn("[IW2] Could not unmap kernel shadow: %lu\n", GetLastError());
                return;
            }
            kernel = {};
            if (kernel_shadow.empty())
                return;
            std::error_code error;
            fs::remove(kernel_shadow, error);
            if (!error)
                fs::remove(kernel_shadow.parent_path(), error);
            if (error)
                console::warn("[IW2] Could not remove kernel shadow: %s\n", error.message().c_str());
            kernel_shadow.clear();
        }

        bool load_kernel()
        {
            fs::path kernel_path, modules, data;
            try
            {
                kernel_path = configured_path(L"IW2_KERNEL_DLL", L"iw2/iw2_kernel.dll");
                modules = configured_path(L"IW2_MODULES_DIR", L"iw2/modules");
                data = configured_path(L"IW2_DATA_DIR", L"iw2/data");
                const auto directory = fs::temp_directory_path() / ("iw2-kernel-" +
                    std::to_string(GetCurrentProcessId()) + "-" + std::to_string(Clock::now().time_since_epoch().count()));
                if (!fs::create_directory(directory))
                {
                    console::warn("[IW2] Kernel shadow directory already exists\n");
                    return false;
                }
                kernel_shadow = directory / L"iw2_kernel.dll";
                fs::copy_file(kernel_path, kernel_shadow);
            }
            catch (const fs::filesystem_error& error)
            {
                console::warn("[IW2] Could not stage the kernel shadow: %s\n", error.what());
                return false;
            }
            kernel.image = LoadLibraryExW(kernel_shadow.c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!kernel.image)
            {
                console::warn("[IW2] Could not load kernel shadow: %lu\n", GetLastError());
                return false;
            }

#define IW2_BIND(member, symbol) \
            kernel.member = reinterpret_cast<decltype(kernel.member)>(GetProcAddress(kernel.image, #symbol)); \
            if (!kernel.member) return false
            IW2_BIND(start, iw2_kernel_start);
            IW2_BIND(stop, iw2_kernel_stop);
            IW2_BIND(command, iw2_kernel_command);
            IW2_BIND(tick, iw2_kernel_tick);
            IW2_BIND(pre, iw2_kernel_render_pre);
            IW2_BIND(post, iw2_kernel_render_post);
            IW2_BIND(scene, iw2_kernel_render_scene);
            IW2_BIND(scene_callbacks, iw2_kernel_scene_callbacks);
            IW2_BIND(poll, iw2_kernel_poll_hot_reload);
            IW2_BIND(module_status, iw2_kernel_module_status);
            IW2_BIND(logs, iw2_kernel_read_logs);
            IW2_BIND(visit_dvars, iw2_kernel_visit_dvars);
            IW2_BIND(set_dvar, iw2_kernel_set_dvar_text);
#undef IW2_BIND
            kernel.patch_world_shader = reinterpret_cast<decltype(kernel.patch_world_shader)>(
                GetProcAddress(kernel.image, "iw2_kernel_patch_world_shader"));
            if (!kernel.start(modules.c_str(), data.c_str()))
                return false;
            autoload_directory = std::move(modules);
            return true;
        }
    }

    class component final : public component_interface
    {
    public:
        void post_unpack() override
        {
            if (game::environment::is_dedi())
                return;
            if (!load_kernel())
            {
                console::warn("[IW2] Could not start iw2/iw2_kernel.dll\n");
                release_kernel();
                command::add("iw2_hdr_status", [] { print_status(); });
                return;
            }
            active = true;
            wchar_t material_env[2]{};
            material_hooks = kernel.patch_world_shader &&
                GetEnvironmentVariableW(L"IW2_WORLD_MATERIAL", material_env, 2) == 1 && material_env[0] == L'1';
            if (material_hooks)
                material_hooks = install_material_draws();
            if (material_hooks)
            {
                material_rewriter = kernel.patch_world_shader;
                material_enabled = true;
                if (auto** import = find_device_import(); import && *import)
                {
                    original_create_device.store(reinterpret_cast<decltype(&D3D11CreateDevice)>(*import), std::memory_order_release);
                    if (!patch_slot(import, reinterpret_cast<void*>(&create_material_device)))
                        console::warn("[IW2/material] Could not intercept the early device import\n");
                }
                else
                    console::warn("[IW2/material] Early device import unavailable; will attach on the renderer tick\n");
                patch_material_device(dx::device);
            }
            const auto* site = reinterpret_cast<const unsigned char*>(world_view_call);
            if (readable(site, world_view_call_bytes.size()) &&
                std::equal(world_view_call_bytes.begin(), world_view_call_bytes.end(), site))
            {
                utils::hook::call(world_view_call, reinterpret_cast<void*>(&finalize_world_view));
                std::copy_n(site, installed_world_view_call.size(), installed_world_view_call.begin());
                camera_hook_installed = true;
            }
            else
                console::warn("[IW2] World view call site differs from the native pin\n");
            command::add("mod", [](const command::params& args)
            {
                if (args.size() > 2 && std::string_view(args[1]) == "exec")
                    forward(args, {}, 2);
                else
                    forward(args, "mod", 1);
            });
            command::add("iw2_hdr_inject", [](const command::params& args)
            {
                hdr_switch = args.size() < 2 || std::atoi(args[1]) != 0;
                console::info("[IW2/hdr] injection switch %s\n", hdr_switch.load() ? "on" : "off");
            });
            command::add("iw2_hdr_trigger", [](const command::params& args)
            {
                {
                    std::lock_guard lock(trigger_mutex);
                    trigger_text = args.size() > 1 ? args[1] : default_triggers;
                }
                targets_dirty = true;
                console::info("[IW2/hdr] triggers: %s\n", args.size() > 1 ? args[1] : default_triggers);
            });
            command::add("iw2_hdr_trace", [](const command::params& args)
            {
                const int binds = args.size() > 1 ? std::max(1, std::atoi(args[1])) : 600;
                start_trace(binds);
                console::info("[IW2/hdr] tracing the next %d render-target binds into iw2/data/hdr_trace.txt\n", binds);
            });
            command::add("iw2_hdr_status", [] { print_status(); });
            command::add("iw2_material_capture", [](const command::params& args)
            {
                if (material_hooks && args.size() > 1)
                    material_enabled = std::atoi(args[1]) != 0;
                console::info("[IWZ local] GL PROBE name=iw2_material enabled=%d shaders=%llu indexed=%llu instanced=%llu candidates=%llu matched_targets=%llu clears=%llu draws=%llu frames=%llu unique=%llu\n",
                    material_enabled.load() ? 1 : 0, static_cast<unsigned long long>(material_shaders.load()),
                    static_cast<unsigned long long>(material_indexed.load()),
                    static_cast<unsigned long long>(material_instanced.load()),
                    static_cast<unsigned long long>(material_candidates.load()),
                    static_cast<unsigned long long>(material_world_draws.load()),
                    static_cast<unsigned long long>(material_clears.load()), static_cast<unsigned long long>(material_draws.load()),
                    static_cast<unsigned long long>(material_frames.load()),
                    static_cast<unsigned long long>(material_unique.load()));
            });
            command::add("iw2_depth_status", []
            {
                std::lock_guard lock(state_mutex);
                const auto& s = depth_status;
                console::info("[IW2] frame=%llu valid_scene_depth=%s dxgi_format=%u srv_format=%u "
                    "width=%u height=%u samples=%u live_camera=%s\n",
                    static_cast<unsigned long long>(s.frame), s.valid ? "yes" : "no",
                    static_cast<unsigned>(s.format), static_cast<unsigned>(s.srv_format),
                    s.width, s.height, s.samples, s.live_camera ? "yes" : "no");
            });
            scheduler::loop(install_render_hooks, scheduler::pipeline::renderer);
            scheduler::loop(main_tick, scheduler::pipeline::main);
#ifdef PARIS_DEBUGGER_PRESENT_LISTENER
            paris_see::set_before_capture(&on_before_capture);
#endif
        }

        void pre_destroy() override
        {
#ifdef PARIS_DEBUGGER_PRESENT_LISTENER
            paris_see::set_before_capture(nullptr);
#endif
            hdr_enabled = false;
            material_enabled = false;
            {
                std::lock_guard lock(material_rewriter_mutex);
                material_rewriter = nullptr;
            }
            for (int i = 0; i < 2000 && hdr_inflight.load() > 0; ++i)
                std::this_thread::sleep_for(1ms);
            targets_snapshot.store(std::shared_ptr<const Targets>());
            std::lock_guard lock(state_mutex);
            active = false;
            indexed_call.restore();
            instanced_call.restore();
            rendered_before_capture = false;
            pre_captured_frame = {};
            pending_commands = {};
            if (camera_hook_installed &&
                std::equal(installed_world_view_call.begin(), installed_world_view_call.end(),
                    reinterpret_cast<const unsigned char*>(world_view_call)))
                utils::hook::copy(world_view_call, world_view_call_bytes.data(), world_view_call_bytes.size());
            reset_depth_frame();
            pending_camera.reset();
            depth_view.Reset();
            depth_copy.Reset();
            for (const auto& [address, patch] : patches)
                if (*address == patch.replacement)
                    exchange_slot(address, patch.replacement, patch.original);
            if (kernel.image)
            {
                if (kernel.stop())
                    release_kernel();
                else
                    console::error("[IW2] Kernel shutdown incomplete. Keeping its DLL mapped.\n");
            }
        }
    };
}

REGISTER_COMPONENT(iw2_bridge::component)
