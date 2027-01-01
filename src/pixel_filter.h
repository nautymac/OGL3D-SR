#pragma once
#include <string>

// WineD3D emits this two-dimensional sampler for both its fixed-function and
// lighting programs. Leave other samplers, shader stages and texture ops alone.
static bool InjectPixelFilter(const std::string& src, std::string& out)
{
    constexpr char decl[] = "uniform sampler2D ps_sampler0;";
    constexpr char call[] = "texture(ps_sampler0, ";
    constexpr char replacement[] = "s3d_pixelSample(";
    const auto at = src.find(decl);
    if (at == std::string::npos || src.find("s3d_Pixel") != std::string::npos ||
        src.find("#version 440") == std::string::npos)
        return false;
    const auto insertAt = at + sizeof(decl) - 1;
    auto pos = src.find(call, insertAt);
    if (pos == std::string::npos) return false;
    out = src;
    do {
        out.replace(pos, sizeof(call) - 1, replacement);
        pos = out.find(call, pos + sizeof(replacement) - 1);
    } while (pos != std::string::npos);

    // Insert last so the original sampling path inside the helper is intact.
    out.insert(insertAt, R"glsl(
uniform vec4 s3d_Pixel; // strength, pass (atlas=1, cache=2), supersampling, reserved

// Centre samples respect the sampler's sRGB decode policy. Keep zero-alpha
// padding out of colour comparisons and interpolation.
vec4 s3d_pixelTap(vec2 p, vec2 invSize)
{
    return textureLod(ps_sampler0, (p + 0.5) * invSize, 0.0);
}
float s3d_pixelDistance(vec4 a, vec4 b)
{
    vec4 d = abs(a - b);
    return max(max(d.r, d.g), max(d.b, d.a));
}
vec4 s3d_pixelSample(vec2 uv)
{
    if (s3d_Pixel.x < 0.5 || s3d_Pixel.y < 0.5)
        return texture(ps_sampler0, uv);
    vec2 size = vec2(textureSize(ps_sampler0, 0));
    vec2 invSize = 1.0 / size;
    vec2 p = uv * size;
    vec2 cell = floor(p);
    vec2 f = fract(p) - 0.5;
    vec2 a = abs(f);
    vec2 dir = sign(f);
    vec2 dx = vec2(dir.x, 0.0), dy = vec2(0.0, dir.y);
    float gain = clamp((s3d_Pixel.x - 1.0) * 0.5, 0.0, 1.0);
    if (s3d_Pixel.y < 1.5) {
        vec4 c = s3d_pixelTap(cell, invSize);
        if (s3d_Pixel.z < 1.5 || c.a < 0.02 ||
            any(lessThan(cell, vec2(1.0))) || any(greaterThanEqual(cell, size - 1.0)))
            return c;
        // A diagonal contour has a pair of matching neighbours facing this
        // subpixel. Require support on the opposite sides so isolated dots,
        // stripes and one-pixel outlines keep their original centres.
        vec4 h = s3d_pixelTap(cell + dx, invSize);
        vec4 v = s3d_pixelTap(cell + dy, invSize);
        if (max(abs(h.a - c.a), abs(v.a - c.a)) > 0.06) return c;
        float contrast = min(s3d_pixelDistance(c, h), s3d_pixelDistance(c, v));
        float pair = 1.0 - smoothstep(0.14, 0.65, s3d_pixelDistance(h, v) / max(contrast, 0.04));
        if (pair <= 0.0 || contrast < 0.04) return c;
        float back = max(s3d_pixelDistance(c, s3d_pixelTap(cell - dx, invSize)),
                         s3d_pixelDistance(c, s3d_pixelTap(cell - dy, invSize)));
        float support = 1.0 - smoothstep(0.30, 0.95, back / contrast);
        float corner = smoothstep(0.22, 0.78, a.x + a.y) * smoothstep(0.0, 0.22, min(a.x, a.y));
        float w = mix(0.36, 0.96, gain) * corner * support * pair;
        return vec4(mix(c.rgb, (h.rgb + v.rgb) * 0.5, w), c.a);
    }
    // The lighting atlas packs colour and normals side by side. Constrain
    // all four taps to the same half even when a coordinate lands on a seam.
    float halfWidth = floor(size.x * 0.5);
    vec2 lo = vec2(cell.x >= halfWidth ? halfWidth : 0.0, 0.0);
    vec2 hi = lo + vec2(halfWidth, size.y) - 1.0;
    vec4 c = s3d_pixelTap(clamp(cell, lo, hi), invSize);
    vec4 h = s3d_pixelTap(clamp(cell + dx, lo, hi), invSize);
    vec4 v = s3d_pixelTap(clamp(cell + dy, lo, hi), invSize);
    vec4 d = s3d_pixelTap(clamp(cell + dir, lo, hi), invSize);
    // Only interpolate near the edge of each texel. The final pass smooths
    // the cache grid without widening the contour by a source sprite pixel.
    float width = mix(0.17, 0.49, gain) * (s3d_Pixel.z < 1.5 ? 0.8 : 1.0);
    vec2 t = 0.5 * smoothstep(vec2(0.5 - width), vec2(0.5), a);
    vec4 w = vec4(1.0 - t.x, t.x, 1.0 - t.x, t.x) * vec4(1.0 - t.y, 1.0 - t.y, t.y, t.y);
    vec4 aw = w * vec4(c.a, h.a, v.a, d.a);
    float alpha = dot(aw, vec4(1.0));
    vec3 rgb = c.rgb * aw.x + h.rgb * aw.y + v.rgb * aw.z + d.rgb * aw.w;
    return vec4(alpha > 0.0001 ? rgb / alpha : c.rgb, alpha);
}
// Preserve explicit mip bias calls exactly.
vec4 s3d_pixelSample(vec2 uv, float bias)
{
    return texture(ps_sampler0, uv, bias);
}
)glsl");
    return true;
}
