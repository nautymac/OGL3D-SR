// Included by stereo.cpp inside the GL context namespace. A promoted cache can be a packed
// material atlas (colour, normals). A scene cache uses a separate pair per colour texture.
// Redirect both eyes only for a pass starting with a full clear, and only for this frame.
void DropCache(Ctx* c, CachePair& cache)
{
    if (!cache.source) return;
    R.DeleteFramebuffers(2, cache.fb);
    if (cache.nativeFb[0]) R.DeleteFramebuffers(2, cache.nativeFb);
    R.DeleteTextures(2, cache.tex);
    R.DeleteRenderbuffers(2, cache.depth);
    cache = {};
    --c->cacheCount;
}

void DropScene(Ctx* c, GLuint texture)
{
    auto it = c->scenes.find(texture);
    if (it == c->scenes.end()) return;
    DropCache(c, it->second);
    c->scenes.erase(it);
}

// A configured scene is a single normalized colour texture. One FBO can alternate
// between several such textures, then be reused for a completely unrelated atlas.
bool CacheEnabled()
{
    return g_cfg.pixelArt ? (g_cfg.cacheSS > 1 && g_cfg.sceneWidth > 0 && g_cfg.sceneHeight > 0)
                          : (g_cfg.cacheSS > 1 || g_cfg.pixelFilter);
}

bool SceneSize(const FboInfo& f)
{
    return g_cfg.pixelArt && CacheEnabled() && f.w == g_cfg.sceneWidth && f.h == g_cfg.sceneHeight;
}

CachePair* SceneInput(Ctx* c, GLuint texture)
{
    auto it = c->scenes.find(texture);
    if (it == c->scenes.end()) return nullptr;
    CachePair& p = it->second;
    if (p.frame != g_frame || p.scale <= 1) return nullptr;
    TexInfo* ti = FindTex(texture);
    return ti && !ti->picture && ti->right == p.originalRight && ti->ifmt == p.format &&
           ti->w == g_cfg.sceneWidth && ti->h == g_cfg.sceneHeight && ti->levels == 1 ? &p : nullptr;
}

bool SingleColor(const FboInfo& f)
{
    const Att& a = f.att[0];
    if (a.kind != GL_TEXTURE || a.level || a.layer >= 0 || f.nDrawBufs != 1 ||
        f.drawBufs[0] != GL_COLOR_ATTACHMENT0) return false;
    for (int i = 1; i < kMaxColorAttachments; ++i) if (f.att[i].kind) return false;
    return true;
}

CachePair* TargetCache(Ctx* c, FboInfo& f)
{
    if (f.cache.frame == g_frame && f.cache.scale > 1) return &f.cache;
    if (c->scenes.empty() || !SceneSize(f) || !SingleColor(f)) return nullptr;
    CachePair* p = SceneInput(c, f.att[0].id);
    const bool depth = f.att[kAttDepth].kind || f.att[kAttStencil].kind;
    return p && depth == (p->depth[0] != 0) ? p : nullptr;
}

// SetAttachment runs after the real GL attachment has changed. Keep a private
// native-sized destination per eye so a later partial pass or CPU read still
// sees valid pixels. Normalized draws in this frame continue using the large pair.
void ResolveScene(Ctx* c, FboInfo& f)
{
    CachePair* p = TargetCache(c, f);
    if (!p || !p->nativeFb[0] || !p->needsResolve) return;
    const bool clipped = R.IsEnabled(GL_SCISSOR_TEST) != 0;
    if (clipped) R.Disable(GL_SCISSOR_TEST);
    for (int e=0; e<2; ++e) {
        R.BindFramebuffer(GL_READ_FRAMEBUFFER, p->fb[e]);
        R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, p->nativeFb[e]);
        R.BlitFramebuffer(0, 0, f.w*p->scale, f.h*p->scale, 0, 0, f.w, f.h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    R.BindFramebuffer(GL_READ_FRAMEBUFFER, RealFb(c, c->readFb));
    R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, RealFb(c, c->drawFb));
    if (clipped) R.Enable(GL_SCISSOR_TEST);
    p->needsResolve = false;
}

struct CacheViewport {
    GLfloat viewport[4];
    GLint scissor[4];
    bool clipped;
    void apply(int n) const
    {
        if (R.ViewportIndexedf)
            R.ViewportIndexedf(0, viewport[0]*n, viewport[1]*n, viewport[2]*n, viewport[3]*n);
        else
            R.Viewport((GLint)viewport[0]*n, (GLint)viewport[1]*n, (GLsizei)viewport[2]*n, (GLsizei)viewport[3]*n);
        if (clipped) R.Scissor(scissor[0]*n, scissor[1]*n, scissor[2]*n, scissor[3]*n);
    }
    void scale(int n)
    {
        // D3D9 can set a fractional viewport origin via ARB_viewport_array.
        R.GetFloatv(GL_VIEWPORT, viewport);
        clipped = R.IsEnabled(GL_SCISSOR_TEST) != 0;
        if (clipped) R.GetIntegerv(GL_SCISSOR_BOX, scissor);
        apply(n);
    }
    void restore() const { apply(1); }
};

void StartCache(Ctx* c, FboInfo& f)
{
    const bool scene = SceneSize(f);
    if (g_cfg.pixelArt ? !scene : !f.promoted) return;
    if (!g_cfg.flatEnable || g_cfg.flatRule != 1 || !c->isMain || !f.stereo) return;
    const Att& a = f.att[0];
    if (!SingleColor(f)) return;
    TexInfo* ti = FindTex(a.id);
    if (!ti || !ti->right || ti->viewOf || ti->picture || ti->target != GL_TEXTURE_2D ||
        (ti->ifmt != GL_RGBA8 && ti->ifmt != GL_SRGB8_ALPHA8 && !(scene && ti->ifmt == GL_RGBA)) ||
        ti->levels != 1) return;
    const bool depth = f.att[kAttDepth].kind || f.att[kAttStencil].kind;
    const int n = g_cfg.cacheSS, w = n*f.w, h = n*f.h;
    if (scene) {
        if (ti->w != f.w || ti->h != f.h || !R.BlitFramebuffer || w > 4096 || h > 4096) return;
        // Bound both the number of live textures and the worst-case GPU allocation.
        if (!c->scenes.count(a.id) && (c->scenes.size() >= 12 ||
                (c->scenes.size()+1)*w*h > 16u*1024*1024)) return;
        GLboolean mask[4] = {};
        R.GetBooleanv(GL_COLOR_WRITEMASK, mask);
        if (!mask[0] || !mask[1] || !mask[2] || !mask[3]) return;
    }
    if (R.IsEnabled(GL_SCISSOR_TEST)) {
        GLint box[4];
        R.GetIntegerv(GL_SCISSOR_BOX, box);
        if (box[0] > 0 || box[1] > 0 || box[0]+box[2] < f.w || box[1]+box[3] < f.h) return;
    }
    auto& pair = scene ? c->scenes[a.id] : f.cache;
    if (pair.source && (pair.originalRight != ti->right || pair.source != a.id ||
                        (scene && (pair.format != ti->ifmt || (pair.scale > 1 && depth != (pair.depth[0] != 0))))))
        DropCache(c, pair);
    if (pair.source) {
        pair.frame = g_frame;
        return;
    }
    if (!scene && c->cacheCount >= 2) return;
    ++c->cacheCount;
    pair.source = a.id;
    pair.originalRight = ti->right;
    pair.format = ti->ifmt;
    pair.frame = g_frame;
    if (n == 1 || !R.TexStorage2D || w > 4096 || h > 4096 || !R.ViewportIndexedf) {
        Log("layer cache: %dx%d scale 1, filter %d", f.w, f.h, g_cfg.pixelFilter);
        return;
    }
    GLint bound = 0, rb = 0;
    R.GetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    R.GetIntegerv(GL_RENDERBUFFER_BINDING, &rb);
    R.GenTextures(2, pair.tex);
    R.GenFramebuffers(2, pair.fb);
    if (scene) R.GenFramebuffers(2, pair.nativeFb);
    if (depth) R.GenRenderbuffers(2, pair.depth);
    bool complete = true;
    R.BindTexture(GL_TEXTURE_2D, a.id);
    const GLenum params[] = {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T};
    GLint values[4];
    for (int k=0; k<4; ++k) R.GetTexParameteriv(GL_TEXTURE_2D, params[k], &values[k]);
    for (int e=0; e<2; ++e) {
        if (scene) {
            R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, pair.nativeFb[e]);
            R.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, e ? ti->right : a.id, 0);
            if (R.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) complete = false;
        }
        R.BindTexture(GL_TEXTURE_2D, pair.tex[e]);
        R.TexStorage2D(GL_TEXTURE_2D, 1, ti->ifmt == GL_RGBA ? GL_RGBA8 : ti->ifmt, w, h);
        for (int k=0; k<4; ++k) R.TexParameteri(GL_TEXTURE_2D, params[k], values[k]);
        R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, pair.fb[e]);
        R.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pair.tex[e], 0);
        if (depth) {
            R.BindRenderbuffer(GL_RENDERBUFFER, pair.depth[e]);
            R.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
            R.FramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, pair.depth[e]);
        }
        if (R.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) complete = false;
    }
    R.BindTexture(GL_TEXTURE_2D, bound);
    R.BindRenderbuffer(GL_RENDERBUFFER, rb);
    R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, RealFb(c, c->drawFb));
    if (complete) pair.scale = n;
    else {
        R.DeleteFramebuffers(2, pair.fb);
        if (scene) R.DeleteFramebuffers(2, pair.nativeFb);
        R.DeleteTextures(2, pair.tex);
        R.DeleteRenderbuffers(2, pair.depth);
        for (int i=0; i<2; ++i) pair.nativeFb[i] = pair.fb[i] = pair.tex[i] = pair.depth[i] = 0;
        Log("layer cache: incomplete supersampled pair, keeping native targets");
    }
    Log("%s cache: texture %u, %dx%d -> %dx%d per eye, scale %d, depth %d, pixel filter %d",
        scene ? "scene" : "layer", a.id, f.w, f.h, f.w*pair.scale, f.h*pair.scale, pair.scale, depth, g_cfg.pixelFilter);
}

// While rendering a cache, use its enlarged viewport. During composition substitute its
// per-eye texture AFTER the normal texture swap. The game's textures stay bound between draws.
struct CacheDraw {
    Ctx* c;
    CachePair* target = nullptr;
    CacheViewport vp;
    struct Input { GLuint unit; CachePair* cache; };
    Input inputs[kMaxUnits];
    int count = 0;
    CacheDraw(Ctx* ctx, GLuint right, ProgInfo* pi) : c(ctx)
    {
        if (!c->cacheCount && (!pi || pi->locPixel < 0)) return;
        GLint unit = -1;
        if (pi && pi->locPixel >= 0 && pi->locSampler0 >= 0 && R.GetUniformiv)
            R.GetUniformiv(c->program, pi->locSampler0, &unit);
        int stage = 0, scale = 1;
        if (g_cfg.pixelArt && !c->scenes.empty() && Active(c)) {
            if (right && c->drawFb) {
                target = TargetCache(c, c->fbo.at(c->drawFb));
                if (target) {
                    target->needsResolve = true;
                    vp.scale(target->scale);
                }
            }
            for (int u=0; u<=c->maxUnit; ++u) {
                GLuint id = c->bound[u][kSlot2D];
                if (!id) continue;
                CachePair* p = SceneInput(c, id);
                if (p && p != target) inputs[count++] = {(GLuint)u, p};
            }
            if (g_traceNow && (target || count))
                Log("T %u.%u scene target %u scale %d inputs %d", g_frame, g_traceDraw,
                    target ? target->source : 0u, target ? target->scale : 1, count);
        } else if (!g_cfg.pixelArt && right && c->cacheCount && CacheEnabled()) {
            for (auto& [fb, f] : c->fbo) {
                CachePair& p = f.cache;
                if (!p.source || p.frame != g_frame) continue;
                TexInfo* ti = FindTex(p.source);
                if (!ti || ti->right != p.originalRight) continue;
                if (fb == c->drawFb) {
                    if (p.scale > 1) {
                        target = &p;
                        vp.scale(p.scale);
                        // A second scissor starting halfway across a packed cache contains
                        // material data. Preserve it even when colour filtering is enabled.
                        if (unit >= 0 && (!vp.clipped || vp.scissor[0] < f.w/2)) {
                            stage = 1;
                            scale = p.scale;
                        }
                    }
                } else {
                    for (int u=0; u<=c->maxUnit; ++u) {
                        if (c->bound[u][kSlot2D] != p.source) continue;
                        if (p.scale > 1 && count < kMaxUnits) inputs[count++] = {(GLuint)u, &p};
                        if (u == unit) {
                            stage = 2;
                            scale = p.scale;
                        }
                    }
                }
            }
        }
        if (pi && pi->locPixel >= 0) {
            R.Uniform4f(pi->locPixel, stage ? (float)g_cfg.pixelFilter : 0.0f, (float)stage, (float)scale, 0.0f);
            if (stage && g_traceNow) Log("T %u.%u pixel filter stage %d scale %d", g_frame, g_traceDraw, stage, scale);
        }
    }
    void beginEye(int e) const
    {
        if (target) R.BindFramebuffer(GL_DRAW_FRAMEBUFFER, target->fb[e]);
        for (int i=0; i<count; ++i) {
            R.ActiveTexture(GL_TEXTURE0 + inputs[i].unit);
            R.BindTexture(GL_TEXTURE_2D, inputs[i].cache->tex[e]);
        }
        if (count) R.ActiveTexture(GL_TEXTURE0 + c->activeUnit);
    }
    void restoreInputs() const
    {
        // Mono intermediate draws do not call SwapTextures.
        for (int i=0; i<count; ++i) {
            R.ActiveTexture(GL_TEXTURE0 + inputs[i].unit);
            R.BindTexture(GL_TEXTURE_2D, inputs[i].cache->source);
        }
        if (count) R.ActiveTexture(GL_TEXTURE0 + c->activeUnit);
    }
    void finish() const
    {
        // SwapTextures(false) restored every cache input (it has a right clone).
        if (target) vp.restore();
    }
};
