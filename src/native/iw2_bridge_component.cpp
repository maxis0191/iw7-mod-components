#include <std_include.hpp>

#include "loader/component_loader.hpp"
#include "component/command.hpp"
#include "component/console/console.hpp"
#include "component/directx.hpp"
#include "component/dvars.hpp"
#include "component/scheduler.hpp"
#include "game/game.hpp"

#include <DirectXMath.h>
#include <utils/hook.hpp>
#include <wrl/client.h>
#include "iw2_kernel_host.h"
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

        // These globals are per-build and match gui::get_swap_chain in this client.
        constexpr uintptr_t active_window_address = 0x148B1BE34;
        constexpr uintptr_t swap_chains_address = 0x148B1BE48;
        constexpr size_t present_slot = 8;
        constexpr size_t om_set_targets_slot = 33;
        constexpr size_t om_set_targets_and_uavs_slot = 34;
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
            decltype(&iw2_kernel_poll_hot_reload) poll{};
            decltype(&iw2_kernel_read_logs) logs{};
            decltype(&iw2_kernel_visit_dvars) visit_dvars{};
            decltype(&iw2_kernel_set_dvar_text) set_dvar{};
        };

        Kernel kernel;
        std::recursive_mutex state_mutex;
        bool active{};
        IDXGISwapChain* active_chain{};
        std::optional<Camera> pending_camera;
        ID3D11DeviceContext* depth_context{};
        ComPtr<ID3D11DepthStencilView> bound_scene_view;
        ComPtr<ID3D11Texture2D> bound_scene_depth;
        ID3D11Texture2D* scene_resource{};
        int scene_pool_index{109};
        bool looked_for_scene{};
        UINT backbuffer_width{}, backbuffer_height{};
        bool captured_scene{};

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

        void reset_depth_frame()
        {
            bound_scene_view.Reset();
            bound_scene_depth.Reset();
            scene_resource = nullptr;
            looked_for_scene = false;
            captured_scene = false;
            pending_depth_status = {};
        }

        bool in_game()
        {
            return game::CL_IsGameClientActive(0) && !game::Com_FrontEndScene_IsActive() && *game::g_world;
        }

        void finalize_world_view(WorldView* view)
        {
            reinterpret_cast<void(*)(WorldView*)>(finalize_view_address)(view);
            if (!view || !in_game())
                return;

            std::lock_guard lock(state_mutex);
            // Take the first complete perspective world view since the preceding Present.
            // Reflection/cubemap helpers use other call sites to finalize matrices.
            const auto& p = view->projection;
            if (active && !pending_camera && p._34 == 1.0f && p._44 == 0.0f &&
                std::isfinite(p._11) && std::isfinite(p._22) && std::isfinite(p._43) &&
                p._11 > 0.0f && p._22 > 0.0f && p._43 > 0.0f &&
                std::isfinite(view->origin.x) && std::isfinite(view->origin.y) && std::isfinite(view->origin.z) &&
                p._33 <= 0.0f && !XMMatrixIsNaN(XMLoadFloat4x4(&view->view)) &&
                !XMMatrixIsInfinite(XMLoadFloat4x4(&view->view)))
                pending_camera = Camera{view->view, p, view->origin};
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
            ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth)
        {
            std::lock_guard lock(state_mutex);
            const auto original = reinterpret_cast<SetTargets>(patches.at(slot(context, om_set_targets_slot)).original);
            original(context, count, targets, depth);
            scene_binding_changed(context, depth);
        }

        void STDMETHODCALLTYPE om_set_targets_and_uavs(ID3D11DeviceContext* context, UINT count,
            ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth, UINT uav_start,
            UINT uav_count, ID3D11UnorderedAccessView* const* uavs, const UINT* initial_counts)
        {
            std::lock_guard lock(state_mutex);
            const auto original = reinterpret_cast<SetTargetsAndUavs>(
                patches.at(slot(context, om_set_targets_and_uavs_slot)).original);
            original(context, count, targets, depth, uav_start, uav_count, uavs, initial_counts);
            if (count != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
                scene_binding_changed(context, depth);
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
            const auto now = Clock::now();
            if (!frame_index)
                first_frame = previous_frame = now;
            const auto delta = std::chrono::duration<float>(now - previous_frame).count();
            previous_frame = now;
            dispatch_commands();
            kernel.tick(delta, ++frame_index);
            if (depth_context && depth_context == dx::deviceContext)
                snapshot_scene(depth_context);
            const bool dispatch = fill_frame(frame, chain);
            auto camera = std::exchange(pending_camera, std::nullopt);
            depth_status = pending_depth_status;
            reset_depth_frame();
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

        void main_tick()
        {
            std::lock_guard lock(state_mutex);
            if (!active)
                return;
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
            if (chain != active_chain || dx::deviceContext != depth_context)
            {
                reset_depth_frame();
                depth_view.Reset();
                depth_copy.Reset();
                active_chain = chain;
                depth_context = dx::deviceContext;
                refresh_swap_chain_extent(chain);

                if (depth_context)
                {
                    patch_slot(slot(depth_context, om_set_targets_slot), reinterpret_cast<void*>(&om_set_targets));
                    patch_slot(slot(depth_context, om_set_targets_and_uavs_slot),
                        reinterpret_cast<void*>(&om_set_targets_and_uavs));
                }
            }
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

        bool load_kernel()
        {
            fs::path kernel_path, modules, data;
            try
            {
                kernel_path = configured_path(L"IW2_KERNEL_DLL", L"iw2/iw2_kernel.dll");
                modules = configured_path(L"IW2_MODULES_DIR", L"iw2/modules");
                data = configured_path(L"IW2_DATA_DIR", L"iw2/data");
            }
            catch (const fs::filesystem_error& error)
            {
                console::warn("[IW2] Could not resolve IW2 paths: %s\n", error.what());
                return false;
            }
            kernel.image = LoadLibraryExW(kernel_path.c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!kernel.image)
                return false;

#define IW2_BIND(member, symbol) \
            kernel.member = reinterpret_cast<decltype(kernel.member)>(GetProcAddress(kernel.image, #symbol)); \
            if (!kernel.member) return false
            IW2_BIND(start, iw2_kernel_start);
            IW2_BIND(stop, iw2_kernel_stop);
            IW2_BIND(command, iw2_kernel_command);
            IW2_BIND(tick, iw2_kernel_tick);
            IW2_BIND(pre, iw2_kernel_render_pre);
            IW2_BIND(post, iw2_kernel_render_post);
            IW2_BIND(poll, iw2_kernel_poll_hot_reload);
            IW2_BIND(logs, iw2_kernel_read_logs);
            IW2_BIND(visit_dvars, iw2_kernel_visit_dvars);
            IW2_BIND(set_dvar, iw2_kernel_set_dvar_text);
#undef IW2_BIND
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
                if (kernel.image)
                    FreeLibrary(kernel.image);
                kernel = {};
                return;
            }
            active = true;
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
            std::lock_guard lock(state_mutex);
            active = false;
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
                {
                    FreeLibrary(kernel.image);
                    kernel = {};
                }
                else
                    console::error("[IW2] Kernel shutdown incomplete. Keeping its DLL mapped.\n");
            }
        }
    };
}

REGISTER_COMPONENT(iw2_bridge::component)
