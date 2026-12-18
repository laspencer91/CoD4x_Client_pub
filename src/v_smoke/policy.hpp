#pragma once
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>

namespace vsmoke {
inline constexpr char default_policy[] = "v1";

// Server-owned numeric settings. X(name, default, minimum, maximum)
#define SMOKE_POLICY_FIELDS(X) \
    X(style, 0.f, 0.f, 1.f) \
    X(density, .07f, .001f, 1.f) \
    X(radius, 255.f, 32.f, 512.f) \
    X(height, 224.f, 32.f, 512.f) \
    X(bloom_time, 2.5f, .1f, 30.f) \
    X(thicken, .5f, .05f, 3.f) \
    X(shadow_strength, .80f, 0.f, 1.f) \
    X(lightgrid_strength, .55f, 0.f, 1.f) \
    X(duration, 11.5f, 1.f, 90.f) \
    X(fade_time, 2.f, .1f, 30.f) \
    X(brightness, .63f, .1f, 2.f) \
    X(variation, .8f, 0.f, 3.f) \
    X(edge_softness, .40f, .05f, .8f) \
    X(height_gradient, .32f, 0.f, 1.f) \
    X(billow_size, 275.f, 20.f, 1000.f) \
    X(billow_strength, 1.6f, 0.f, 3.f) \
    X(billow_speed, 1.f, .1f, 4.f) \
    X(wisp_size, 76.f, 10.f, 500.f) \
    X(wisp_strength, 1.52f, 0.f, 3.f) \
    X(wisp_speed, 1.f, .1f, 4.f) \
    X(rise_speed, 1.f, .1f, 4.f) \
    X(tint_r, 1.05f, 0.f, 2.f) \
    X(tint_g, 1.01f, 0.f, 2.f) \
    X(tint_b, .94f, 0.f, 2.f) \
    X(tint_amount, .16f, 0.f, 1.f)

struct Policy {
#define DECLARE_POLICY(name, value, lo, hi) float name = value;
    SMOKE_POLICY_FIELDS(DECLARE_POLICY)
#undef DECLARE_POLICY
};
struct PolicyField { const char* name; float Policy::*member; float minimum, maximum; };
inline constexpr PolicyField policy_fields[]{
#define DEFINE_POLICY_FIELD(name, value, lo, hi) {#name, &Policy::name, lo, hi},
    SMOKE_POLICY_FIELDS(DEFINE_POLICY_FIELD)
#undef DEFINE_POLICY_FIELD
};
#undef SMOKE_POLICY_FIELDS

inline bool parse_policy(std::string_view text, Policy& output) {
    if (text.empty() || text.size() > 1024) return false;
    std::istringstream stream{std::string(text)};
    std::string token;
    if (!(stream >> token) || token != default_policy) return false;
    Policy next;
    bool used[sizeof(policy_fields) / sizeof(policy_fields[0])]{};
    while (stream >> token) {
        const auto separator = token.find('=');
        if (separator == std::string::npos || separator + 1 == token.size()) return false;
        const auto name = token.substr(0, separator), number = token.substr(separator + 1);
        char* end = nullptr; const float value = std::strtof(number.c_str(), &end);
        if (end != number.c_str() + number.size() || !std::isfinite(value)) return false;
        bool found = false;
        for (unsigned i = 0; i < sizeof(used) / sizeof(used[0]); ++i) {
            const auto& field = policy_fields[i];
            if (name != field.name) continue;
            if (used[i] || value < field.minimum || value > field.maximum) return false;
            used[i] = true; found = true; next.*field.member = value; break;
        }
        if (!found) return false;
    }
    if (next.style != 0 && next.style != 1) return false;
    if (next.fade_time >= next.duration || next.bloom_time > next.duration - next.fade_time) return false;
    output = next;
    return true;
}

}
