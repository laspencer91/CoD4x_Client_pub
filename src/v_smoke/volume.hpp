#pragma once
#include "policy.hpp"
#include "light_cache.hpp"
#include "world_light.hpp"
#include <wrl/client.h>

namespace vsmoke {
// A fixed grid per detonation. A 64 Hz clock gives every viewer the same
// growth and fade for a given scene time, independent of frame rate.
struct Volume {
    static constexpr int side = 32;
    static_assert(side / 4 == WorldLight::side);
    unsigned serial = 0;
    int tick = -1, shadow_tick = -1;
    WorldLight world;
    Microsoft::WRL::ComPtr<IDirect3DVolumeTexture9> density, light;

    static DensityMip grow(float age, const Policy& p) {
        DensityMip grid{side, side, side, {}};
        grid.pixels.resize(side * side * side);
        const float fade = std::clamp((p.duration - age) / p.fade_time, 0.f, 1.f);
        for (int z = 0; z < side; ++z) {
            const float h = (z + .5f) / side * 1.6f - .3f;
            const float dz = h < 0 ? h * 8.f : h * (.65f + .35f * h);
            for (int y = 0; y < side; ++y) {
                const float dy = ((y + .5f) / side - .5f) * 2.5f;
                for (int x = 0; x < side; ++x) {
                    const float dx = ((x + .5f) / side - .5f) * 2.5f;
                    const float r2 = dx*dx + dy*dy + dz*dz;
                    if (r2 >= 1.f) continue;
                    const float arrival = p.bloom_time * r2;
                    const float body = std::clamp((age - arrival) / p.thicken, 0.f, 1.f);
                    grid.pixels[x + side * (y + side*z)] = uint8_t(200.f * body * fade + .5f);
                }
            }
        }
        return grid;
    }

    static bool upload(IDirect3DVolumeTexture9 *texture, int level, const DensityMip& mip, int stride) {
        D3DLOCKED_BOX box{};
        if (FAILED(texture->LockBox(level, &box, nullptr, 0))) return false;
        for (int z = 0; z < mip.d; ++z) for (int y = 0; y < mip.h; ++y) {
            std::memcpy(static_cast<uint8_t*>(box.pBits) + z * box.SlicePitch + y * box.RowPitch,
                        mip.pixels.data() + (z * mip.h + y) * mip.w * stride, mip.w * stride);
        }
        return SUCCEEDED(texture->UnlockBox(level));
    }

    bool allocate(IDirect3DDevice9 *device) {
        constexpr int n = WorldLight::side;
        if (!density && FAILED(device->CreateVolumeTexture(side, side, side, 4, 0, D3DFMT_L8,
                D3DPOOL_MANAGED, &density, nullptr))) return false;
        if (!light && FAILED(device->CreateVolumeTexture(n, n, n, 1, 0, D3DFMT_A8R8G8B8,
                D3DPOOL_MANAGED, &light, nullptr))) return false;
        return true;
    }

    bool update(IDirect3DDevice9 *device, const smokeView_t& view, const Policy& p, float age,
                const float *minimum, const float *extent, const float *sun) {
        const int mature = int(std::ceil((p.bloom_time + p.thicken) * 64));
        int next = int(age * 64);
        if (age < p.duration - p.fade_time) next = std::min(next, mature);
        if (tick == next) return true;
        constexpr int n = WorldLight::side;
        if (!allocate(device)) return false;
        if (tick < 0) world.sample(view.grid, minimum, extent, p.lightgrid_strength);
        // Quantize the shadow sample itself, even after a missed update or a
        // spectator joining mid-bloom. The last growth sample remains cached.
        const int last = next == mature ? mature : next - next % 8;
        auto mip = grow(next / 64.f, p);
        for (int level = 0; level < 4; ++level) {
            if (!upload(density.Get(), level, mip, 1)) return false;
            if (level == 2 && (shadow_tick < 0 || (p.shadow_strength > 0 && last != shadow_tick))) {
                const int dims[] = {side, side, side};
                const float size[] = {extent[0], extent[1], extent[2]};
                const float dir[] = {sun[0], sun[1], sun[2]};
                DensityMip shadow{};
                if (p.shadow_strength > 0) {
                    auto coarse = last == next ? mip : grow(last / 64.f, p).reduced().reduced();
                    shadow = bake_light_cache(coarse, dims, size, dir, p.density);
                }
                DensityMip bgra{n, n, n, {}};
                bgra.pixels.resize(n*n*n*4);
                for (size_t i = 0; i < world.rgb.size(); ++i) {
                    const auto &rgb = world.rgb[i];
                    bgra.pixels[4*i] = rgb[2];
                    bgra.pixels[4*i+1] = rgb[1];
                    bgra.pixels[4*i+2] = rgb[0];
                    bgra.pixels[4*i+3] = shadow.pixels.empty() ? 255 : shadow.pixels[i];
                }
                if (!upload(light.Get(), 0, bgra, 4)) return false;
                shadow_tick = last;
            }
            if (level < 3) mip = mip.reduced();
        }
        tick = next;
        return true;
    }
};
} // namespace vsmoke
