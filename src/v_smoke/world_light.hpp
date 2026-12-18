#pragma once
#include "renderer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace vsmoke {
// CoD4 stores irradiance as 56 RGB triples per palette entry. Distribute nearby
// map probes over the light volume once per grenade. No map pointers are retained.
struct WorldLight {
    static constexpr int side = 8;
    static constexpr float daylight = 88.f; // reference intensity in CoD4 palette units
    using RGB = std::array<uint8_t, 3>;
    std::array<RGB, side*side*side> rgb;

    static unsigned short word(const unsigned char *p) {
        return p[0] | (p[1] << 8);
    }

    void sample(const smokeGrid_t& g, const float *minimum, const float *extent, float strength) {
        rgb.fill({255, 255, 255});
        if (strength == 0 || !g.raw || !g.entries || !g.colors || !g.rows ||
            !g.mins || !g.maxs || g.rowAxis > 1 || g.colAxis != 1 - g.rowAxis ||
            g.rawSize > (1u << 24) || g.entryCount > (1u << 24) || g.colorCount > 65536)
            return;

        struct Sum {
            float color[3]{}, weight = 0;
            void add(const float *c, float w) {
                for (int i = 0; i < 3; ++i) color[i] += c[i] * w;
                weight += w;
            }
        };
        std::array<Sum, side*side*side> probes{};
        Sum average;
        auto cell = [&](int coord, unsigned axis) {
            const float world = axis == 2 ? (coord - 2048) * 64.f : (coord - 4096) * 32.f;
            return (world - minimum[axis]) * side / extent[axis] - .5f;
        };
        auto outside = [](float p) { return p <= -1 || p >= side; };
        for (int r = g.mins[g.rowAxis]; r <= g.maxs[g.rowAxis]; ++r) {
            const float row = cell(r, g.rowAxis);
            if (outside(row)) continue;
            const unsigned offset = g.rows[r - g.mins[g.rowAxis]];
            if (offset == 0xffff) continue;
            size_t pos = offset * 4;
            if (pos + 12 > g.rawSize) return;
            const auto *header = g.raw + pos;
            int col = word(header), remaining = word(header + 2);
            const int zbase = word(header + 4), levels = word(header + 6);
            uint32_t entry;
            std::memcpy(&entry, header + 8, sizeof(entry));
            pos += 12;
            // Each run gives the number of columns, height and (when occupied)
            // the starting Z relative to this row. Empty runs have no Z field.
            while (remaining) {
                if (pos + 2 > g.rawSize) return;
                int count = g.raw[pos++], height = g.raw[pos++];
                if (!count || count > remaining || entry > g.entryCount ||
                    unsigned(count * height) > g.entryCount - entry) return;
                remaining -= count;
                if (!height) { col += count; continue; }
                const int bytes = levels > 255 ? 2 : 1;
                if (pos + bytes > g.rawSize) return;
                int z = bytes == 1 ? g.raw[pos] : word(g.raw + pos);
                pos += bytes;
                if (z + height > levels) return;
                for (int i = 0; i < count; ++i, ++col, entry += height) {
                    const float column = cell(col, g.colAxis);
                    if (outside(column)) continue;
                    for (int k = 0; k < height; ++k) {
                        const float level = cell(zbase + z + k, 2);
                        if (outside(level)) continue;
                        unsigned palette = word(g.entries + 4 * (entry + k));
                        if (palette >= g.colorCount) continue;
                        auto *color = g.colors + palette * 56 * 3;
                        float c[3]{};
                        for (int j = 0; j < 56; ++j)
                            for (int a = 0; a < 3; ++a) c[a] += color[j*3+a];
                        average.add(c, 1);
                        float xyz[] = {row, column, level};
                        if (g.rowAxis) std::swap(xyz[0], xyz[1]);
                        int base[3];
                        for (int a = 0; a < 3; ++a) base[a] = int(std::floor(xyz[a]));
                        for (int tap = 0; tap < 8; ++tap) {
                            float w = 1;
                            int index = 0;
                            for (int a = 2; a >= 0; --a) {
                                int n = base[a] + ((tap >> a) & 1);
                                if (n < 0 || n >= side) { w = 0; break; }
                                index = index * side + n;
                                w *= 1 - std::abs(xyz[a] - n);
                            }
                            if (w > 0) probes[index].add(c, w);
                        }
                    }
                }
            }
        }
        if (!average.weight) return;
        for (size_t i = 0; i < rgb.size(); ++i) {
            const auto& probe = probes[i].weight > .01f ? probes[i] : average;
            for (int a = 0; a < 3; ++a) {
                const float channel = probe.color[a] / (56 * daylight * probe.weight);
                const float value = std::clamp(channel, .3f, 1.f);
                rgb[i][a] = uint8_t(std::lround(255 * (1 + strength * (value - 1))));
            }
        }
    }
};
} // namespace vsmoke
