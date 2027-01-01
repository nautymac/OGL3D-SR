#pragma once

// Source textures stay untouched. A game can swap several times without drawing, and
// the depth estimator must always see the original disparity. Neither shader sees an
// atlas, the other eye, the overlay or the panel's interleaved output.
static GLuint PixelEyeProgram()
{
    static const char* source[] = {
        R"GLSL(#version 150
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL",
        R"GLSL(#version 150
uniform sampler2D eye;
uniform vec4 params;  // width, height, strength, radius
out vec4 result;
vec3 tap(ivec2 p) {
    return texelFetch(eye, clamp(p, ivec2(0), ivec2(params.xy) - 1), 0).rgb;
}
float distanceRGB(vec3 a, vec3 b) {
    vec3 d = abs(a - b);
    return max(d.r, max(d.g, d.b));
}
// At an enlarged stair corner two adjacent neighbours agree with each other,
// and both opposite neighbours agree with the centre. An isolated pixel, a
// thin stroke or a straight border fails that test.
vec4 corner(ivec2 p, vec3 c, int r) {
    vec3 l = tap(p - ivec2(r, 0)), u = tap(p + ivec2(0, r));
    vec3 h = tap(p + ivec2(r, 0)), v = tap(p - ivec2(0, r));
    float dl = distanceRGB(l, c), du = distanceRGB(u, c);
    float dh = distanceRGB(h, c), dv = distanceRGB(v, c);
    float contrast = min(max(dl, dh), max(du, dv));
    float support = max(min(dl, dh), min(du, dv));
    vec3 x = dl > dh ? l : h, y = du > dv ? u : v;
    float mismatch = max(support, distanceRGB(x, y)) / max(0.008, contrast);
    float w = smoothstep(0.008, 0.06, contrast) * (1.0 - smoothstep(0.12, 0.56, mismatch));
    return vec4((x + y) * 0.5, w);
}
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(eye, p, 0);
    vec4 edge = corner(p, c.rgb, 1);
    if (params.w > 1.0) {
        vec4 broad = corner(p, c.rgb, int(params.w));
        // Keep an isolated one-pixel feature even if it sits near a wide corner.
        if (broad.a * 0.38 > edge.a) {
            float keepX = min(distanceRGB(c.rgb, tap(p+ivec2(1,0))), distanceRGB(c.rgb, tap(p-ivec2(1,0))));
            float keepY = min(distanceRGB(c.rgb, tap(p+ivec2(0,1))), distanceRGB(c.rgb, tap(p-ivec2(0,1))));
            if (max(keepX, keepY) < 0.02) edge = vec4(broad.rgb, broad.a * 0.38);
        }
    }
    result = vec4(mix(c.rgb, edge.rgb, params.z * edge.a), c.a);
}
)GLSL"
    };
    GLuint program = R.CreateProgram();
    if (!program) return 0;
    for (int i = 0; i < 2; ++i) {
        GLuint sh = R.CreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        GLint ok = 0;
        R.ShaderSource(sh, 1, &source[i], nullptr);
        R.CompileShader(sh);
        R.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char msg[512] = {};
            R.GetShaderInfoLog(sh, sizeof(msg), nullptr, msg);
            Log("pixel art: shader compile failed: %s", msg);
            R.DeleteShader(sh);
            R.DeleteProgram(program);
            return 0;
        }
        R.AttachShader(program, sh);
        R.DeleteShader(sh);
    }
    R.LinkProgram(program);
    GLint ok = 0;
    R.GetProgramiv(program, GL_LINK_STATUS, &ok);
    if (ok) return program;
    R.DeleteProgram(program);
    return 0;
}

static bool FilterPixelEyes(Ctx* c)
{
    auto& p = c->pixel;
    if (p.failed) return false;
    auto fail = [&]() {
        Log("pixel art: unavailable, using unmodified eyes");
        p.failed = true;
        return false;
    };
    if (!R.GenVertexArrays || !R.BindVertexArray || !R.CreateShader || !R.Uniform4f) return fail();
    GlStateGuard guard(c);
    if (!p.program) {
        p.program = PixelEyeProgram();
        if (!p.program) return fail();
        p.params = R.GetUniformLocation(p.program, "params");
        R.UseProgram(p.program);
        R.Uniform1i(R.GetUniformLocation(p.program, "eye"), 0);
        R.GenVertexArrays(1, &p.vao);
        if (!p.vao || p.params < 0) return fail();
    }
    R.ActiveTexture(GL_TEXTURE0);
    if (R.BindSampler) R.BindSampler(0, 0);
    if (p.w != c->winW || p.h != c->winH) {
        R.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        R.BindTexture(GL_TEXTURE_2D, c->rightDefColor);
        GLint fmt = 0;
        R.GetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &fmt);
        p.srgb = fmt == GL_SRGB8_ALPHA8;
        if (!p.fb[0]) {
            R.GenTextures(2, p.tex);
            R.GenFramebuffers(2, p.fb);
        }
        p.w = c->winW;
        p.h = c->winH;
        for (int i = 0; i < 2; ++i) {
            if (!p.tex[i] || !p.fb[i]) return fail();
            R.BindTexture(GL_TEXTURE_2D, p.tex[i]);
            R.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            R.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            R.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            R.TexImage2D(GL_TEXTURE_2D, 0, p.srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8,
                         p.w, p.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, p.fb[i]);
            R.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p.tex[i], 0);
            if (R.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return fail();
            GLint width = 0, height = 0;
            R.GetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
            R.GetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
            if (width != p.w || height != p.h) return fail();
        }
        Log("pixel art: separate eyes %dx%d, strength %d, %s", p.w, p.h,
            g_cfg.pixelFilter, p.srgb ? "sRGB" : "RGBA8");
    }
    // Match automatic sRGB decoding on texture fetch with encoding on write.
    if (p.srgb) R.Enable(GL_FRAMEBUFFER_SRGB);
    R.Viewport(0, 0, p.w, p.h);
    R.BindVertexArray(p.vao);
    R.UseProgram(p.program);
    const float strength[] = {0.f, 0.23f, 0.45f, 0.66f};
    R.Uniform4f(p.params, (float)p.w, (float)p.h, strength[g_cfg.pixelFilter],
                p.h >= 1620 ? 3.f : p.h >= 900 ? 2.f : 1.f);
    for (int i = 0; i < 2; ++i) {
        R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, p.fb[i]);
        R.BindTexture(GL_TEXTURE_2D, i ? c->rightDefColor : c->leftSrc == c->vbbFbo ? c->vbbColor : c->leftCopyTex);
        R.DrawArrays(GL_TRIANGLES, 0, 3);
    }
    return true;
}
