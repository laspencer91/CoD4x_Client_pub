// Volumetric smoke by FiR3. Engine callbacks and server selection live in cl_smoke.c.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "renderer.h"
#include "policy.hpp"
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

extern "C" const unsigned char smoke_noise[], smoke_noise_end[], smoke_shaders[], smoke_shaders_end[];

namespace {
using Microsoft::WRL::ComPtr;
using vsmoke::Policy;

struct Cloud {
    float origin[3];
    int start;
};
struct State {
    Policy policy;
    int divisor = 2;
    bool enabled = false;
    std::array<Cloud, 32> clouds{};
    unsigned count = 0;
};
std::mutex lock;
State state;
std::string last_policy;
std::atomic<bool> ready{false};
std::atomic<unsigned> draws{0};

enum Pass { Full, Reduced, Composite, PassCount };
struct Resources {
    IDirect3DDevice9 *device = nullptr;
    ComPtr<IDirect3DPixelShader9> shaders[2][PassCount];
    ComPtr<IDirect3DVolumeTexture9> noise;
    ComPtr<IDirect3DTexture9> colour, depth;
    ComPtr<IDirect3DSurface9> colour_surface, depth_surface;
    unsigned width = 0, height = 0, targets = 0;
    bool initialized = false;

    bool load_noise(IDirect3DDevice9 *device)
    {
        constexpr int size = 128;
        if (smoke_noise_end - smoke_noise != size * size * size * 4)
            return false;
        std::vector<uint8_t> pixels(smoke_noise, smoke_noise_end);
        if (FAILED(device->CreateVolumeTexture(size, size, size, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &noise, nullptr))) return false;
        int w = size;
        for (unsigned level = 0; level < noise->GetLevelCount(); ++level)
        {
            D3DLOCKED_BOX box{};
            if (FAILED(noise->LockBox(level, &box, nullptr, 0))) return false;
            for (int z = 0; z < w; ++z) for (int y = 0; y < w; ++y) for (int x = 0; x < w; ++x)
            {
                const auto* source = pixels.data() + 4 * (x + w * (y + size_t(w) * z));
                auto* dest = static_cast<uint8_t*>(box.pBits) + z * box.SlicePitch + y * box.RowPitch + x * 4;
                dest[0] = source[2]; dest[1] = source[1]; dest[2] = source[0]; dest[3] = source[3];
            }
            noise->UnlockBox(level);
            if (w == 1) break;
            const int n = w / 2;
            std::vector<uint8_t> next(size_t(n) * n * n * 4);
            for (int z = 0; z < n; ++z) for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x)
                for (int c = 0; c < 4; ++c)
                {
                    unsigned sum = 0;
                    for (int dz = 0; dz < 2; ++dz) for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx)
                        sum += pixels[4 * (2 * x + dx + w * (2 * y + dy + size_t(w) * (2 * z + dz))) + c];
                    next[4 * (x + n * (y + size_t(n) * z)) + c] = static_cast<uint8_t>(sum / 8);
                }
            pixels = std::move(next); w = n;
        }
        return true;
    }

    bool init(IDirect3DDevice9 *d)
    {
        if (device == d) return initialized;
        *this = {};
        device = d;
        D3DCAPS9 caps{};
        if (FAILED(d->GetDeviceCaps(&caps)) || caps.PixelShaderVersion < D3DPS_VERSION(3, 0)
            || caps.MaxVolumeExtent < 128 || !load_noise(d)) return false;
        targets = std::min(4u, unsigned(caps.NumSimultaneousRTs));
        const auto *cursor = smoke_shaders;
        for (auto &style : shaders) for (auto &shader : style) {
            DWORD size;
            if (smoke_shaders_end - cursor < 4) return false;
            std::memcpy(&size, cursor, 4);
            cursor += 4;
            if (size < 8 || size % 4 || size > smoke_shaders_end - cursor ||
                FAILED(d->CreatePixelShader(reinterpret_cast<const DWORD*>(cursor), &shader))) return false;
            cursor += size;
        }
        initialized = cursor == smoke_shaders_end;
        return initialized;
    }

    bool allocate(unsigned w, unsigned h)
    {
        if (targets < 2) return false;
        if (width == w && height == h) return colour_surface && depth_surface;
        width = w;
        height = h;
        colour_surface.Reset();
        depth_surface.Reset();
        colour.Reset();
        depth.Reset();
        return SUCCEEDED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                               D3DPOOL_DEFAULT, &colour, nullptr))
            && SUCCEEDED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F,
                                               D3DPOOL_DEFAULT, &depth, nullptr))
            && SUCCEEDED(colour->GetSurfaceLevel(0, &colour_surface))
            && SUCCEEDED(depth->GetSurfaceLevel(0, &depth_surface));
    }
} gpu;

// D3D9 state blocks exclude render targets and the depth/stencil surface.
struct SavedState {
    IDirect3DDevice9 *device;
    ComPtr<IDirect3DStateBlock9> block;
    ComPtr<IDirect3DSurface9> colour[4], depth;
    bool capture()
    {
        if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &block))) return false;
        for (unsigned i = 0; i < gpu.targets; ++i) device->GetRenderTarget(i, &colour[i]);
        device->GetDepthStencilSurface(&depth);
        return colour[0] != nullptr;
    }
    ~SavedState()
    {
        if (!block || !colour[0]) return;
        device->SetDepthStencilSurface(nullptr);
        for (unsigned i = 1; i < gpu.targets; ++i) device->SetRenderTarget(i, nullptr);
        for (unsigned i = 0; i < gpu.targets; ++i) device->SetRenderTarget(i, colour[i].Get());
        device->SetDepthStencilSurface(depth.Get());
        block->Apply();
    }
};

void setup(IDirect3DDevice9 *d, IDirect3DBaseTexture9 *depth)
{
    d->SetDepthStencilSurface(nullptr);
    for (unsigned i = 1; i < gpu.targets; ++i) d->SetRenderTarget(i, nullptr);
    d->SetVertexShader(nullptr);
    d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
    d->SetRenderState(D3DRS_ZENABLE, FALSE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_COLORWRITEENABLE1, 15);
    for (int i = 0; i < 4; ++i) {
        const DWORD address = i ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP;
        d->SetSamplerState(i, D3DSAMP_ADDRESSU, address);
        d->SetSamplerState(i, D3DSAMP_ADDRESSV, address);
        d->SetSamplerState(i, D3DSAMP_ADDRESSW, address);
        d->SetSamplerState(i, D3DSAMP_SRGBTEXTURE, FALSE);
        d->SetSamplerState(i, D3DSAMP_MAXMIPLEVEL, 0);
        d->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, 0);
        d->SetSamplerState(i, D3DSAMP_MINFILTER, i ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        d->SetSamplerState(i, D3DSAMP_MAGFILTER, i ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        d->SetSamplerState(i, D3DSAMP_MIPFILTER, i ? D3DTEXF_NONE : D3DTEXF_LINEAR);
    }
    d->SetTexture(0, gpu.noise.Get());
    d->SetTexture(1, depth);
}

bool draw_quad(IDirect3DDevice9 *d, IDirect3DPixelShader9 *shader, D3DVIEWPORT9 viewport)
{
    const float x = viewport.X - .5f, y = viewport.Y - .5f;
    const float x1 = x + viewport.Width, y1 = y + viewport.Height;
    const float vertices[4][6] = {
        {x,y,0,1,0,0}, {x1,y,0,1,1,0}, {x,y1,0,1,0,1}, {x1,y1,0,1,1,1}
    };
    return SUCCEEDED(d->SetViewport(&viewport)) && SUCCEEDED(d->SetPixelShader(shader))
        && SUCCEEDED(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(vertices[0])));
}

bool draw_cloud(IDirect3DDevice9 *d, IDirect3DSurface9 *scene, const smokeView_t &v,
                D3DSURFACE_DESC depth, const State &snapshot, const Cloud &cloud)
{
    const auto &p = snapshot.policy;
    const float age = std::max(0.f, float(int64_t(v.time) - cloud.start) * .001f);
    const float bloom = std::clamp(age / p.bloom_time, .001f, 1.f);
    const float fade = std::clamp((p.duration - age) / p.fade_time, 0.f, 1.f);
    const unsigned w = v.width, h = v.height, divisor = snapshot.divisor;
    const unsigned rw = (w + divisor - 1) / divisor, rh = (h + divisor - 1) / divisor;
    const float *o = cloud.origin;
    const float params[][4] = {
        {v.eye[0], v.eye[1], v.eye[2], 1.f/w},
        {v.axis[0][0], v.axis[0][1], v.axis[0][2], 1.f/h},
        {-v.axis[1][0], -v.axis[1][1], -v.axis[1][2], v.tanX},
        {v.axis[2][0], v.axis[2][1], v.axis[2][2], v.tanY},
        {o[0]-1.25f*p.radius, o[1]-1.25f*p.radius, o[2]-.3f*p.height, 0},
        {2.5f*p.radius, 2.5f*p.radius, 1.6f*p.height, 0},
        {v.time*.001f, p.density, 5.f + std::clamp((p.edge_softness-.4f)*25.f, 0.f, 5.f), fade*fade},
        {o[0], o[1], o[2], o[2]+p.height},
        {p.billow_size, p.billow_strength, p.edge_softness, 1.6f},
        {p.wisp_size, p.wisp_strength, 12.f*p.rise_speed, bloom},
        {p.brightness, p.height_gradient, p.variation, 255.f},
        {float(w)/depth.Width, float(h)/depth.Height, float(v.x)/depth.Width, float(v.y)/depth.Height},
        {1.f/rw, 1.f/rh, float(rw), float(rh)},
        {p.tint_r, p.tint_g, p.tint_b, p.tint_amount},
        {p.billow_speed, p.wisp_speed, 1.f/bloom, std::max(0.f, (p.edge_softness-.4f)*2.1f)}
    };
    if (FAILED(d->SetPixelShaderConstantF(0, params[0], std::size(params)))) return false;
    const auto &shaders = gpu.shaders[int(p.style)];
    bool reduced = false;
    if (divisor > 1 && gpu.allocate(rw, rh)) {
        d->SetTexture(2, nullptr);
        d->SetTexture(3, nullptr);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 15);
        reduced = SUCCEEDED(d->SetRenderTarget(0, gpu.colour_surface.Get()))
            && SUCCEEDED(d->SetRenderTarget(1, gpu.depth_surface.Get()))
            && draw_quad(d, shaders[Reduced].Get(), {0, 0, rw, rh, 0, 1});
        d->SetRenderTarget(1, nullptr);
    }
    if (FAILED(d->SetRenderTarget(0, scene))) return false;
    if (reduced) {
        d->SetTexture(2, gpu.colour.Get());
        d->SetTexture(3, gpu.depth.Get());
    }
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
    return draw_quad(d, shaders[reduced ? Composite : Full].Get(), {DWORD(v.x), DWORD(v.y), w, h, 0, 1});
}

float distance(const Cloud &c, const smokeView_t &v)
{
    return (c.origin[0]-v.eye[0])*v.axis[0][0] + (c.origin[1]-v.eye[1])*v.axis[0][1]
         + (c.origin[2]-v.eye[2])*v.axis[0][2];
}
} // namespace

int Smoke_Configure(const char *text, int divisor, int reset)
{
    std::lock_guard<std::mutex> guard(lock);
    if (reset || last_policy != text) {
        state = {};
        last_policy = text;
        state.enabled = vsmoke::parse_policy(text, state.policy);
        ready = false;
        draws = 0;
    }
    state.divisor = divisor;
    return state.enabled;
}

int Smoke_Spawn(const float *origin, int time)
{
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(origin[i]) || std::abs(origin[i]) > 131072) return 0;
    std::lock_guard<std::mutex> guard(lock);
    if (!ready || !state.enabled || state.count == state.clouds.size()) return 0;
    for (unsigned i = 0; i < state.count; ++i) {
        const Cloud &c = state.clouds[i];
        if (c.start == time && std::equal(c.origin, c.origin+3, origin)) return 1;
    }
    state.clouds[state.count++] = {{origin[0], origin[1], origin[2]}, time};
    return 1;
}

void Smoke_Status(char *text, unsigned size)
{
    std::lock_guard<std::mutex> guard(lock);
    const char *mode = state.enabled ? "enabled" : last_policy.empty() ? "stock" : "invalid policy";
    std::snprintf(text, size, "%s ready=%d style=%.0f divisor=%d clouds=%u draws=%u", mode,
                  int(ready.load()), state.policy.style, state.divisor, state.count, draws.load());
}

void Smoke_DeviceLost()
{
    ready = false;
    gpu = {};
}

void Smoke_Draw(IDirect3DDevice9 *device, IDirect3DSurface9 *scene,
                IDirect3DBaseTexture9 *depth, const smokeView_t *view)
{
    const auto &v = *view;
    D3DSURFACE_DESC desc{};
    if (!scene || !depth || depth->GetType() != D3DRTYPE_TEXTURE ||
        FAILED(static_cast<IDirect3DTexture9*>(depth)->GetLevelDesc(0, &desc)) ||
        v.width <= 0 || v.height <= 0 || !std::isfinite(v.tanX) || !std::isfinite(v.tanY) ||
        !gpu.init(device)) {
        ready = false;
        return;
    }
    State snapshot;
    {
        std::lock_guard<std::mutex> guard(lock);
        if (!state.enabled) return;
        ready = true;
        auto begin = state.clouds.begin();
        auto end = std::remove_if(begin, begin + state.count, [&](const Cloud &c) {
            const auto elapsed = int64_t(v.time) - c.start;
            return elapsed < -1000 || elapsed >= state.policy.duration * 1000;
        });
        state.count = unsigned(end - begin);
        if (!state.count) return;
        snapshot = state;
    }
    auto begin = snapshot.clouds.begin();
    std::sort(begin, begin + snapshot.count, [&](const Cloud &a, const Cloud &b) {
        return distance(a, v) > distance(b, v);
    });
    SavedState saved{device};
    if (!saved.capture()) { ready = false; return; }
    setup(device, depth);
    for (unsigned i = 0; i < snapshot.count; ++i) {
        const auto &cloud = snapshot.clouds[i];
        if (v.time < cloud.start) continue;
        if (!draw_cloud(device, scene, v, desc, snapshot, cloud)) {
            ready = false;
            break;
        }
        ++draws;
    }
}
