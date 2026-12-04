#pragma once
// Explicit D3D11 pipeline-state save/restore for one context, immediate or deferred.
//
// SwapDeviceContextState is not available on deferred contexts, and the engine's contexts carry state we
// must give back byte for byte (its own state cache assumes nothing changed). The host brackets every
// scene-HDR module call with capture()/restore(). Used by the IW7 bridge and by the offline DX11 test
// (the same code runs in both, so the test proves what the game runs).
//
// Covered: OM render targets, depth view, UAVs after the RTVs, blend (factor, mask), depth-stencil (ref),
// rasterizer, viewports, scissors; IA input layout and topology; VS/HS/DS/GS/PS shaders (no class
// instances: IW7 does not use dynamic linkage); PS constant buffers 0-1, samplers 0-3, SRVs 0-7.
// Not covered (the injected passes do not touch them): vertex/index buffers, VS/GS/HS/DS/CS resources,
// stream output, predication, compute state.
#include <d3d11.h>
#include <algorithm>
#include <cstring>

namespace iw2 {

class Dx11StateBlock {
public:
    static constexpr UINT rtvSlots = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;   // 8
    static constexpr UINT psSrvSlots = 8;
    static constexpr UINT psCbSlots = 2;
    static constexpr UINT psSamplerSlots = 4;
    static constexpr UINT viewSlots = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE; // 16

    Dx11StateBlock() = default;
    Dx11StateBlock(const Dx11StateBlock&) = delete;
    Dx11StateBlock& operator=(const Dx11StateBlock&) = delete;
    ~Dx11StateBlock() { release(); }

    void capture(ID3D11DeviceContext* c)
    {
        release();
        c->OMGetRenderTargets(rtvSlots, rtv, &dsv);
        rtvCount = 0;
        for (UINT i = 0; i < rtvSlots; ++i)
            if (rtv[i])
                rtvCount = i + 1;
        // UAV slots share the OM stage with the RTVs and start right after them.
        uavCount = rtvSlots - rtvCount;
        if (uavCount)
            c->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, rtvCount, uavCount, uav);
        c->OMGetBlendState(&blend, blendFactor, &sampleMask);
        c->OMGetDepthStencilState(&depth, &stencilRef);
        c->RSGetState(&raster);
        viewportCount = viewSlots;
        c->RSGetViewports(&viewportCount, viewports);
        scissorCount = viewSlots;
        c->RSGetScissorRects(&scissorCount, scissors);
        c->IAGetInputLayout(&layout);
        c->IAGetPrimitiveTopology(&topology);
        c->VSGetShader(&vs, nullptr, nullptr);
        c->HSGetShader(&hs, nullptr, nullptr);
        c->DSGetShader(&ds, nullptr, nullptr);
        c->GSGetShader(&gs, nullptr, nullptr);
        c->PSGetShader(&ps, nullptr, nullptr);
        c->PSGetConstantBuffers(0, psCbSlots, cb);
        c->PSGetSamplers(0, psSamplerSlots, sampler);
        c->PSGetShaderResources(0, psSrvSlots, srv);
        captured = true;
    }

    void restore(ID3D11DeviceContext* c)
    {
        if (!captured)
            return;
        c->IASetInputLayout(layout);
        c->IASetPrimitiveTopology(topology);
        c->VSSetShader(vs, nullptr, 0);
        c->HSSetShader(hs, nullptr, 0);
        c->DSSetShader(ds, nullptr, 0);
        c->GSSetShader(gs, nullptr, 0);
        c->PSSetShader(ps, nullptr, 0);
        c->PSSetConstantBuffers(0, psCbSlots, cb);
        c->PSSetSamplers(0, psSamplerSlots, sampler);
        // Clear first so a stale binding of the injected passes can never conflict with the restored OM state.
        ID3D11ShaderResourceView* none[psSrvSlots]{};
        c->PSSetShaderResources(0, psSrvSlots, none);
        c->OMSetBlendState(blend, blendFactor, sampleMask);
        c->OMSetDepthStencilState(depth, stencilRef);
        c->RSSetState(raster);
        c->RSSetViewports(viewportCount, viewports);
        c->RSSetScissorRects(scissorCount, scissors);
        if (uavCount) {
            UINT keep[rtvSlots];
            std::fill(std::begin(keep), std::end(keep), static_cast<UINT>(-1));
            c->OMSetRenderTargetsAndUnorderedAccessViews(rtvCount, rtv, dsv, rtvCount, uavCount, uav, keep);
        } else {
            c->OMSetRenderTargets(rtvCount, rtv, dsv);
        }
        c->PSSetShaderResources(0, psSrvSlots, srv);
    }

    // Pointer-wise comparison of the covered state (used by the offline test).
    bool same(const Dx11StateBlock& o) const
    {
        const auto eq = [](auto* const* a, auto* const* b, UINT n) {
            for (UINT i = 0; i < n; ++i)
                if (a[i] != b[i])
                    return false;
            return true;
        };
        return captured && o.captured && rtvCount == o.rtvCount && eq(rtv, o.rtv, rtvSlots) && dsv == o.dsv &&
               uavCount == o.uavCount && eq(uav, o.uav, uavCount) && blend == o.blend &&
               std::memcmp(blendFactor, o.blendFactor, sizeof(blendFactor)) == 0 && sampleMask == o.sampleMask &&
               depth == o.depth && stencilRef == o.stencilRef && raster == o.raster &&
               viewportCount == o.viewportCount &&
               std::memcmp(viewports, o.viewports, sizeof(D3D11_VIEWPORT) * viewportCount) == 0 &&
               scissorCount == o.scissorCount &&
               std::memcmp(scissors, o.scissors, sizeof(D3D11_RECT) * scissorCount) == 0 &&
               layout == o.layout && topology == o.topology && vs == o.vs && hs == o.hs && ds == o.ds &&
               gs == o.gs && ps == o.ps && eq(cb, o.cb, psCbSlots) && eq(sampler, o.sampler, psSamplerSlots) &&
               eq(srv, o.srv, psSrvSlots);
    }

    void release()
    {
        const auto drop = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        for (auto& p : rtv) drop(p);
        for (auto& p : uav) drop(p);
        for (auto& p : cb) drop(p);
        for (auto& p : sampler) drop(p);
        for (auto& p : srv) drop(p);
        drop(dsv); drop(blend); drop(depth); drop(raster); drop(layout);
        drop(vs); drop(hs); drop(ds); drop(gs); drop(ps);
        captured = false;
    }

private:
    ID3D11RenderTargetView* rtv[rtvSlots]{};
    ID3D11DepthStencilView* dsv{};
    ID3D11UnorderedAccessView* uav[rtvSlots]{};
    UINT rtvCount{}, uavCount{};
    ID3D11BlendState* blend{};
    float blendFactor[4]{};
    UINT sampleMask{};
    ID3D11DepthStencilState* depth{};
    UINT stencilRef{};
    ID3D11RasterizerState* raster{};
    D3D11_VIEWPORT viewports[viewSlots]{};
    UINT viewportCount{};
    D3D11_RECT scissors[viewSlots]{};
    UINT scissorCount{};
    ID3D11InputLayout* layout{};
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    ID3D11VertexShader* vs{};
    ID3D11HullShader* hs{};
    ID3D11DomainShader* ds{};
    ID3D11GeometryShader* gs{};
    ID3D11PixelShader* ps{};
    ID3D11Buffer* cb[psCbSlots]{};
    ID3D11SamplerState* sampler[psSamplerSlots]{};
    ID3D11ShaderResourceView* srv[psSrvSlots]{};
    bool captured{};
};

} // namespace iw2
