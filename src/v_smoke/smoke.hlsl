// Volumetric smoke by FiR3

sampler3D noise_volume : register(s0);
sampler2D scene_depth : register(s1); // view-space depth from the engine
sampler2D smoke_colour_buffer : register(s2);
sampler2D smoke_depth_buffer : register(s3);
sampler3D density_volume : register(s4);
sampler3D light_volume : register(s5);
float4 sun : register(c15); // to light, shadow strength
float4 projection : register(c16); // device Z scale and bias
float4 eye : register(c0);
float4 forward : register(c1);
float4 right : register(c2);
float4 up : register(c3);
float4 field_min : register(c4);
float4 field_extent : register(c5);
float4 settings : register(c6); // game seconds, extinction, step size, unused
float4 anchor : register(c7); // grenade xyz, top
float4 shape : register(c8); // billow scale and strength, softness, vertical span
float4 detail : register(c9); // fine scale and strength, rise speed, density scale
float4 look : register(c10); // brightness, ground shading, variation, scale
float4 depth_uv : register(c11);
float4 smoke_buffer_info : register(c12); // inverse dimensions (xy), dimensions (zw)
float4 ambient_tint : register(c13);
float4 animation : register(c14); // billow and wisp speeds, inverse bloom, fringe width

float scene_z(float2 uv)
{
    float d = tex2Dlod(scene_depth, float4(uv * depth_uv.xy + depth_uv.zw, 0, 0)).r;
    // Negative depths are the viewmodel. Preserve the sign for reconstruction
    // and use the magnitude to stop the smoke at the gun or hands.
    return d == 0 ? 65536 : d;
}

float density_at(float3 p, float footprint, out float2 drift)
{
    float4 cloud = anchor;
    float3 uvw = (p - field_min.xyz) / field_extent.xyz;
    float z = (p.z - cloud.z) / (cloud.w - cloud.z);
    drift = 0;
    float near_density = tex3Dlod(density_volume, float4(uvw, 2.5)).r;
    if (near_density <= 0) return 0;
    float gate = saturate(near_density * detail.w * 4);
    float3 local = p - cloud.xyz;
    float billow_time = settings.x * animation.x, wisp_time = settings.x * animation.y;
    float s, c; sincos(billow_time * .1, s, c);
    float3 q = float3(c * local.x - s * local.y, s * local.x + c * local.y, local.z - detail.z * billow_time);
#if SMOKE_RISING_WISPS
    // Limit lateral drift to the upper part of the cloud.
    float lift = saturate(z);
    q *= float3(.44, .44, .31);
    float lod = max(0, log2(max(footprint * 56 / shape.x, 1)));
    float4 n = tex3Dlod(noise_volume, float4(q / shape.x, lod));
    float3 flow = n.bag - .5;
    // Narrow edges expose the full displacement, so keep their outline tighter.
    float strength = shape.y * lerp(.34, 1, saturate(animation.w * 2.5));
    drift = flow.zx;
    float3 warp = clamp(flow * float3(.075, .075, -.16) * strength, -.105, .085);
    warp.xy = clamp(warp.xy, -.04, .04) - float2(c, s) * (.02 * shape.y * lift * lift);
    warp.z *= saturate(z * 2);
#else
    float lod = max(0, log2(max(footprint * 128 / shape.x, 1)));
    float4 n = tex3Dlod(noise_volume, float4(q / shape.x, lod));
    // Bend the density boundary with the same moving billows that shade the rim.
    // Clamp the offset so the opaque core and the contact with the ground stay intact.
    float3 warp = clamp(n.gba - .5, -.4, .4) * float3(.035, .035, .051) * shape.y;
    warp.z *= saturate(abs(z) * 4);
#endif
    float body = saturate(tex3Dlod(density_volume, float4(uvw + warp, 1.5)).r * detail.w);
    float base_surface = (body - .5) * 4;
    float softness = clamp(footprint * .12, shape.z, 1.5);
    if (base_surface + (abs(shape.y) + abs(detail.y)) * gate < -softness) return 0;
    float billow = (dot(n.gba, float3(.55, .3, .15)) - .5) * 2 * shape.y;
#if SMOKE_RISING_WISPS
    // Stretch fine strands upward and advect them with the broader flow.
    float3 wisp_p = local + flow * detail.x * .95 - float3(0, 0, detail.z * wisp_time * 2.3);
    wisp_p.xy += wisp_p.z * float2(.24, -.18);
    wisp_p.z *= .55;
    float wisp_lod = max(0, log2(max(footprint * 128 / detail.x, 1)));
    float4 fine = tex3Dlod(noise_volume, float4(wisp_p / detail.x, wisp_lod));
    float wisp = dot(fine.rgb - .5, float3(.55, .30, .15));
    float displacement = billow + wisp * 2.4 * detail.y;
#else
    float3 wisp_p = local + (n.gba - .5) * detail.x * .5 - float3(0, 0, detail.z * wisp_time * 2.3);
    float wisp_lod = max(0, log2(max(footprint * 128 / detail.x, 1)));
    float wisp = tex3Dlod(noise_volume, float4(wisp_p / detail.x, wisp_lod)).r;
    float displacement = billow + (wisp - .5) * 2 * detail.y;
#endif
    // Keep erosion in the outer density band, including at high artist strengths.
    float erosion = saturate((.95 - body) / .3);
    displacement = max(displacement, displacement * erosion);
    float surface = base_surface + displacement * gate;
    // Spread the transition across the low-density fringe without thinning the core.
    float density = smoothstep(-softness, 1.5 * softness, surface);
    // A grazing ray can cross dozens of samples. Thin the whole outer layer
    // so the accumulated opacity builds gradually toward the dense center.
    [branch] if (animation.w > 0) {
        float3 dome = float3((uvw.xy + warp.xy - .5) * 2.5, max(0, z + warp.z * shape.w));
        dome.z *= .65 + .35 * dome.z;
        float inward = 1 - dot(dome, dome) * animation.z + .12 * displacement * gate;
        float t = saturate(inward / animation.w);
        density *= lerp(1, .018 + .982 * t * t * t, saturate(animation.w * 5));
    }
    // Fade the underside before filtering can bleed smoke below the skirt.
    return density * smoothstep(-.125, -.055, z);
}

float3 smoke_colour(float3 p, float height, float2 drift)
{
#if SMOKE_RISING_WISPS
    float3 q = (p - float3(0, 0, detail.z * settings.x)) / look.w;
    q.xy = (q.xy + q.z * float2(.09, -.05)) * 1.35 + drift * .087;
    float4 noise = tex3Dlod(noise_volume, float4(q, 0));
    float n = dot(noise, float4(.68, .10, .14, .08)) * 2 - 1;
#else
    float4 noise = tex3Dlod(noise_volume, float4((p - float3(0, 0, detail.z * settings.x)) / look.w, 0));
    float n = dot(noise.rgb, float3(.80, .12, .08)) * 2 - 1;
#endif
    // Height is relative to the grenade. Tint only the lower part of the cloud.
    float ground = 1 - smoothstep(.04, .48, height);
    float shade = (1 - look.y * (.6 * (1 - height) + .4 * ground)) * max(.1, 1 + look.z * n);
    return lerp(float3(.98, .99, 1), float3(1, .95, .87), ground) * shade * look.x;
}

static const float opaque_transmission = .01;
static const float opaque_tolerance = .0000001;

float4 march(float2 uv, bool reduced, out float depth)
{
    depth = scene_z(uv);
    float3 box_min = field_min.xyz;
    float3 box_max = field_min.xyz + field_extent.xyz;
    float2 ndc = uv * float2(2, -2) + float2(-1, 1);
    float3 ray = normalize(forward.xyz + right.xyz * ndc.x * right.w + up.xyz * ndc.y * up.w);
    float3 inv_ray = 1 / (ray + 1e-8);
    float3 a = (box_min - eye.xyz) * inv_ray, b = (box_max - eye.xyz) * inv_ray;
    float3 lo = min(a, b), hi = max(a, b);
    float start = max(0, max(lo.x, max(lo.y, lo.z)));
    float end = min(hi.x, min(hi.y, hi.z));
    // Bound the march to the dome plus its soft fringe. In normalized coordinates
    // the lower lobe fits inside the same ellipsoid as the upper half.
    float3 scale = float3(2.5, 2.5, shape.w) / field_extent.xyz;
    float3 origin = (eye.xyz - anchor.xyz) * scale;
    float3 direction = ray * scale;
    float aa = dot(direction, direction);
    float bb = dot(origin, direction);
    float disc = bb * bb - aa * (dot(origin, origin) - 1.25 * 1.25);
    if (disc <= 0) return 0;
    float half_span = sqrt(disc);
    start = max(start, (-bb - half_span) / aa);
    end = min(end, (-bb + half_span) / aa);
    // Keep the world sampling grid independent of opaque scene depth. Otherwise
    // a wall changes dt, jitter and density LOD for all smoke in front of it,
    // imprinting its silhouette into the cloud's colour even at full opacity.
    float volume_span = max(0, end - start);
    bool weapon = depth < 0;
    end = min(end, abs(depth) / max(dot(ray, forward.xyz), .001));
    if (end <= start) return 0;
    // A world-space jitter step can skip the entire short eye-to-weapon ray.
    // Integrate that interval at stable midpoints instead.
    float dt = weapon ? (end - start) * .25 : max(settings.z, volume_span / 127);
    float2 pixel = floor(uv / (reduced ? smoke_buffer_info.xy : float2(eye.w, forward.w)));
    float jitter = frac(52.9829189 * frac(dot(pixel, float2(.06711056, .00583715))));
    // Anchor the sampling phase in world space when the eye moves along a ray.
    float distance = start + dt * (weapon ? .5 : frac(jitter - (start + dot(eye.xyz, ray)) / dt));
    float cosine = dot(ray, sun.xyz);
    float phase = .99 / pow(1.01 - .2 * cosine, 1.5);
    float transmission = 1;
    float3 colour = 0;
    // Filter by a display pixel at every quality to preserve distant opacity.
    float pixel_cone = 2 * up.w * forward.w;
    [loop] for (int sample_index = 0; sample_index < 128; ++sample_index)
    {
        if (distance >= end || transmission <= opaque_transmission + opaque_tolerance) break;
        float3 p = eye.xyz + ray * distance;
        float2 drift;
        float density = density_at(p, max(dt * .5, distance * pixel_cone), drift);
        if (density > 0)
        {
            // Each weapon midpoint represents a full quarter of the interval.
            float step_length = weapon ? dt : min(dt, end - distance);
            float opacity = 1 - exp(-density * settings.y * step_length);
            opacity = min(opacity, max(0, 1 - opaque_transmission / transmission));
            float height = saturate((p.z - anchor.z) / max(1, anchor.w - anchor.z));
            // RGB is local irradiance. Alpha is transmission from the sun through the cloud.
            float4 light = tex3Dlod(light_volume, float4((p - field_min.xyz) / field_extent.xyz, 0));
            float3 incident = light.rgb * lerp(1, .5 + .9 * light.a * phase, sun.w);
            colour += transmission * opacity * smoke_colour(p, height, drift) * incident;
            transmission *= 1 - opacity;
        }
        distance += dt;
    }
    const bool opaque = transmission <= opaque_transmission + opaque_tolerance;
    if (opaque) {
        transmission = opaque_transmission;
        // Cache the depth where the ray became opaque. Geometry behind that point
        // must not change the reconstruction weights or trigger a sharper redraw.
        depth = min(depth, distance * dot(ray, forward.xyz));
    }
    float raw_opacity = 1 - transmission;
    float opacity = opaque ? 1 : saturate(raw_opacity / (1 - opaque_transmission));
    // Renormalize premultiplied colour with the opaque core; keep the fringe soft.
    colour *= opacity / max(raw_opacity, 1e-6);
    return float4(colour * lerp(1, ambient_tint.rgb, ambient_tint.w), opacity);
}

float4 full(float2 uv : TEXCOORD0) : COLOR0
{
    float depth;
    return march(uv, false, depth);
}

struct MarchOutput { float4 colour : COLOR0; float4 depth : COLOR1; };
MarchOutput reduced_pass(float2 uv : TEXCOORD0)
{
    MarchOutput result;
    result.depth = 0;
    result.colour = march(uv, true, result.depth.x);
    return result;
}

float4 composite(float2 uv : TEXCOORD0) : COLOR0
{
    float accepted = 0;
    float3 box_min = field_min.xyz;
    float3 box_max = field_min.xyz + field_extent.xyz;
    float2 texel = smoke_buffer_info.xy;
    float2 p = uv * smoke_buffer_info.zw - .5;
    float2 f = frac(p), base = (floor(p) + .5) * texel;
    float2 offsets[4] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1)};
    float weights[4] = {(1-f.x)*(1-f.y), f.x*(1-f.y), (1-f.x)*f.y, f.x*f.y};
    // Background surfaces beyond the volume cannot obscure any of its samples.
    float3 back = lerp(box_min.xyz, box_max.xyz, step(0, forward.xyz));
    float far_depth = dot(back - eye.xyz, forward.xyz);
    float depth = min(scene_z(uv), far_depth);
    float tolerance = depth < 0 ? .5 : max(3, depth * .01);
    float4 colour = 0;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        float2 tap = clamp(base + offsets[i] * texel, texel * .5, 1 - texel * .5);
        float tap_depth = tex2Dlod(smoke_depth_buffer, float4(tap, 0, 0)).r;
        float4 sample_colour = tex2Dlod(smoke_colour_buffer, float4(tap, 0, 0));
        tap_depth = min(tap_depth, far_depth);
        float difference = abs(tap_depth - depth);
        // Reuse fully covered taps for any more distant surface. Keep rejecting
        // nearer foreground geometry, including railings and narrow cutouts.
        if (sample_colour.a >= 1 && tap_depth > 0 && depth >= tap_depth) difference = 0;
        if ((tap_depth < 0) != (depth < 0)) difference = tolerance + 1;
        float weight = weights[i] * float(difference <= tolerance);
        accepted += weight;
        colour += sample_colour * weight;
    }
    // Re-march narrow foreground silhouettes when no matching reduced tap exists.
    [branch] if (accepted < .001) return full(uv);
    return colour / accepted;
}

// The emissive pass uses scene Z. Only the opaque part of the volume
// occludes particles. Never stamp a foreground wall or the viewmodel.
float4 particle_depth(float2 uv : TEXCOORD0, out float zbuffer : DEPTH) : COLOR0
{
    float4 colour = tex2D(smoke_colour_buffer, uv);
    float z = tex2D(smoke_depth_buffer, uv).r;
    clip(min(z, min(colour.a - .999, scene_z(uv) - z - .01)));
    zbuffer = saturate(projection.x + projection.y / max(z, .001));
    return 0;
}
