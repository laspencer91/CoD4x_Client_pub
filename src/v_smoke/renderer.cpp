// Volumetric smoke by FiR3

// Engine callbacks and server selection live in cl_smoke.c.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "renderer.h"
#include "volume.hpp"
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
    unsigned serial;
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
unsigned next_serial;
std::string last_policy;
std::atomic<bool> ready{false};
std::atomic<unsigned> draws{0};

enum Pass { Full, Reduced, Composite, ParticleDepth, PassCount };
struct Resources {
    IDirect3DDevice9 *device = nullptr;
    ComPtr<IDirect3DPixelShader9> shaders[2][PassCount];
    ComPtr<IDirect3DVolumeTexture9> noise;
    ComPtr<IDirect3DTexture9> colour, depth;
    ComPtr<IDirect3DSurface9> colour_surface, depth_surface;
    unsigned width = 0, height = 0, targets = 0;
    bool initialized = false;
    std::vector<vsmoke::Volume> volumes;

    vsmoke::Volume& volume(unsigned serial) {
        for (auto& v : volumes) if (v.serial == serial) return v;
        auto& v = volumes.emplace_back();
        v.serial = serial;
        return v;
    }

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
            || !(caps.TextureCaps & D3DPTEXTURECAPS_MIPVOLUMEMAP) || caps.MaxVolumeExtent < 128 || !load_noise(d)) return false;
        // Leave the stock FX active on devices without the required volume formats.
        vsmoke::Volume probe;
        if (!probe.allocate(d)) return false;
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
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_COLORWRITEENABLE1, 15);
    for (int i = 0; i < 6; ++i) {
        const DWORD address = i ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP;
        d->SetSamplerState(i, D3DSAMP_ADDRESSU, address);
        d->SetSamplerState(i, D3DSAMP_ADDRESSV, address);
        d->SetSamplerState(i, D3DSAMP_ADDRESSW, address);
        d->SetSamplerState(i, D3DSAMP_SRGBTEXTURE, FALSE);
        d->SetSamplerState(i, D3DSAMP_MAXMIPLEVEL, 0);
        d->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, 0);
        d->SetSamplerState(i, D3DSAMP_MINFILTER, i > 0 && i < 4 ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        d->SetSamplerState(i, D3DSAMP_MAGFILTER, i > 0 && i < 4 ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        d->SetSamplerState(i, D3DSAMP_MIPFILTER, i == 0 || i == 4 ? D3DTEXF_LINEAR : D3DTEXF_NONE);
    }
    d->SetTexture(0, gpu.noise.Get());
    d->SetTexture(1, depth);
}

// Bound both passes to the projected volume. Include an extra reduced texel
// on either side so the reconstruction shader never reads a previous cloud.
struct Bounds {
    float left = 1, top = 1, right = 0, bottom = 0;
    bool project(const smokeView_t& v, const float *minimum, const float *extent) {
        bool behind = false, in_front = false;
        for (int i = 0; i < 8; ++i) {
            float x = 0, y = 0, z = 0;
            for (int a = 0; a < 3; ++a) {
                float delta = minimum[a] - v.eye[a] + ((i & (1 << a)) ? extent[a] : 0);
                x -= v.axis[1][a] * delta;
                y -= v.axis[2][a] * delta;
                z += v.axis[0][a] * delta;
            }
            if (z <= .001f) { behind = true; continue; }
            in_front = true;
            x = .5f + .5f * x / (z * v.tanX);
            y = .5f + .5f * y / (z * v.tanY);
            left = std::min(left, x);
            right = std::max(right, x);
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        }
        if (!in_front) return false;
        if (behind) *this = {0, 0, 1, 1};
        return left < right && top < bottom;
    }
    RECT rect(const D3DVIEWPORT9& vp, int pad) const {
        return {LONG(vp.X) + LONG(std::max(0.f, left * vp.Width - pad)),
                LONG(vp.Y) + LONG(std::max(0.f, top * vp.Height - pad)),
                LONG(vp.X) + LONG(std::min(float(vp.Width), std::ceil(right * vp.Width) + pad)),
                LONG(vp.Y) + LONG(std::min(float(vp.Height), std::ceil(bottom * vp.Height) + pad))};
    }
};

bool draw_quad(IDirect3DDevice9 *d, IDirect3DPixelShader9 *shader, D3DVIEWPORT9 viewport, RECT rect)
{
    const float x = viewport.X - .5f, y = viewport.Y - .5f;
    const float x1 = x + viewport.Width, y1 = y + viewport.Height;
    const float vertices[4][6] = {
        {x,y,0,1,0,0}, {x1,y,0,1,1,0}, {x,y1,0,1,0,1}, {x1,y1,0,1,1,1}
    };
    return SUCCEEDED(d->SetViewport(&viewport)) && SUCCEEDED(d->SetScissorRect(&rect))
        && SUCCEEDED(d->SetPixelShader(shader))
        && SUCCEEDED(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(vertices[0])));
}

bool draw_cloud(IDirect3DDevice9 *d, IDirect3DSurface9 *scene, const smokeView_t &v,
                D3DSURFACE_DESC depth, const State &snapshot, const Cloud &cloud, IDirect3DSurface9 *particleDepth)
{
    const auto &p = snapshot.policy;
    const float age = std::max(0.f, float(int64_t(v.time) - cloud.start) * .001f);
    const float bloom = std::clamp(age / p.bloom_time, .001f, 1.f);
    const bool mapSun = std::isfinite(v.sun[0]) && std::isfinite(v.sun[1])
                     && std::isfinite(v.sun[2]) && v.sun[2] > .01f;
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
        {v.time*.001f, p.density, 5.f + std::clamp((p.edge_softness-.4f)*25.f, 0.f, 5.f), 0},
        {o[0], o[1], o[2], o[2]+p.height},
        {p.billow_size, p.billow_strength, p.edge_softness, 1.6f},
        {p.wisp_size, p.wisp_strength, 12.f*p.rise_speed, 1.5f},
        {p.brightness, p.height_gradient, p.variation, 255.f},
        {float(w)/depth.Width, float(h)/depth.Height, float(v.x)/depth.Width, float(v.y)/depth.Height},
        {1.f/rw, 1.f/rh, float(rw), float(rh)},
        {p.tint_r, p.tint_g, p.tint_b, p.tint_amount},
        {p.billow_speed, p.wisp_speed, 1.f/std::max(.08f, bloom), std::max(0.f, (p.edge_softness-.4f)*2.1f)},
        {mapSun ? v.sun[0] : -.45f, mapSun ? v.sun[1] : .35f, mapSun ? v.sun[2] : .82158f, p.shadow_strength},
        {v.projectionZ[0], v.projectionZ[1], 0, 0}
    };
    Bounds bounds;
    if (!bounds.project(v, params[4], params[5])) return true;
    const D3DVIEWPORT9 small{0, 0, rw, rh, 0, 1};
    auto &volume = gpu.volume(cloud.serial);
    if (!volume.update(d, v, p, age, params[4], params[5], params[15])) return false;
    d->SetTexture(4, volume.density.Get());
    d->SetTexture(5, volume.light.Get());
    if (FAILED(d->SetPixelShaderConstantF(0, params[0], std::size(params)))) return false;
    const auto &shaders = gpu.shaders[int(p.style)];
    bool cached = false;
    if ((divisor > 1 || particleDepth) && gpu.allocate(rw, rh)) {
        d->SetTexture(2, nullptr);
        d->SetTexture(3, nullptr);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 15);
        cached = SUCCEEDED(d->SetRenderTarget(0, gpu.colour_surface.Get()))
            && SUCCEEDED(d->SetRenderTarget(1, gpu.depth_surface.Get()))
            && draw_quad(d, shaders[Reduced].Get(), small, bounds.rect(small, 2));
        d->SetRenderTarget(1, nullptr);
    }
    if (FAILED(d->SetRenderTarget(0, scene))) return false;
    if (cached) {
        d->SetTexture(2, gpu.colour.Get());
        d->SetTexture(3, gpu.depth.Get());
    }
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
    const D3DVIEWPORT9 viewport{DWORD(v.x), DWORD(v.y), w, h, 0, 1};
    if (!draw_quad(d, shaders[cached ? Composite : Full].Get(), viewport, bounds.rect(viewport, 0))) return false;
    if (particleDepth && cached && SUCCEEDED(d->SetDepthStencilSurface(particleDepth))) {
        // Store the depth where each ray became opaque for the upcoming native FX draws.
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_ZENABLE, TRUE);
        d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        d->SetRenderState(D3DRS_DEPTHBIAS, 0);
        d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
        bool ok = draw_quad(d, shaders[ParticleDepth].Get(), viewport, bounds.rect(viewport, 0));
        d->SetDepthStencilSurface(nullptr);
        d->SetRenderState(D3DRS_ZENABLE, FALSE);
        d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        if (!ok) return false;
    }
    return true;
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
    state.clouds[state.count++] = {{origin[0], origin[1], origin[2]}, time, ++next_serial};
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
                IDirect3DBaseTexture9 *depth, IDirect3DSurface9 *particleDepth, const smokeView_t *view)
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
        snapshot = state;
    }
    auto begin = snapshot.clouds.begin();
    auto& volumes = gpu.volumes;
    volumes.erase(std::remove_if(volumes.begin(), volumes.end(), [&](const vsmoke::Volume& v) {
        return std::none_of(begin, begin + snapshot.count, [&](const Cloud& c) { return v.serial == c.serial; });
    }), volumes.end());
    if (!snapshot.count) return;
    std::sort(begin, begin + snapshot.count, [&](const Cloud &a, const Cloud &b) {
        return distance(a, v) > distance(b, v);
    });
    SavedState saved{device};
    if (!saved.capture()) { ready = false; return; }
    setup(device, depth);
    for (unsigned i = 0; i < snapshot.count; ++i) {
        const auto &cloud = snapshot.clouds[i];
        if (v.time < cloud.start) continue;
        if (!draw_cloud(device, scene, v, desc, snapshot, cloud, particleDepth)) {
            ready = false;
            break;
        }
        ++draws;
    }
}
