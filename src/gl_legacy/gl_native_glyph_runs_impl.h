/* Native dialogue writers already own positioned BMP code points. Reuse the
 * text renderer's live texture/font-bank resolver without re-encoding and
 * laying out a separate string for every glyph or glow pass. Nothing stores
 * texture names across callbacks, so font-bank retirement remains unchanged. */
typedef struct {
    Renderer* renderer;
    GLLegacyRenderer* gl;
    DataWin* dw;
    Font* font;
    GlFontState fontState;
    bool drawable, grouped;
    unsigned pending;
    GLuint texture;
    float sx, sy;
} GlNativeGlyphRun;

typedef struct {
    GLuint texture;
    int32_t tpag;
    float u0, v0, u1, v1, left, top, right, bottom;
    uint16_t character;
} GlNativeGlyph;

/* A declined callback must leave both GL and Renderer state untouched. Check
 * the complete input before resolving a texture or submitting any geometry. */
static bool glNativeGlyphPreflight(Renderer* renderer, const RendererGlyph* glyphs,
    int32_t count, int32_t stride, float xscale, float yscale) {
    if (count < 0 || count > INT32_MAX / stride || (count && !glyphs) ||
        renderer->drawHalign != 0 || renderer->drawValign != 0 ||
        !isfinite(xscale) || !isfinite(yscale) || !isfinite(renderer->drawAlpha)) return false;
    for (int32_t i = 0; i < count * stride; ++i) {
        if (!isfinite(glyphs[i].x) || !isfinite(glyphs[i].y)) return false;
    }
    DataWin* dw = renderer->dataWin;
    if (renderer->drawFont >= 0 && (uint32_t)renderer->drawFont < dw->font.count) {
        Font* font = &dw->font.fonts[renderer->drawFont];
        if (!isfinite(font->scaleX) || !isfinite(font->scaleY) ||
            !isfinite(xscale * font->scaleX) || !isfinite(yscale * font->scaleY)) return false;
        if (font->isSpriteFont && (font->spriteIndex < 0 ||
            (uint32_t)font->spriteIndex >= dw->sprt.count)) return false;
    }
    return true;
}

static void glNativeGlyphBegin(GlNativeGlyphRun* run, Renderer* renderer,
    int32_t count, float xscale, float yscale) {
    memset(run, 0, sizeof(*run));
    run->renderer = renderer;
    run->gl = (GLLegacyRenderer*)renderer;
    run->dw = renderer->dataWin;
    if (!count) return;
#ifdef ENABLE_GLES1
    if (GLLegacyGLES1_drawingSuppressed()) return;
#endif
    int32_t index = renderer->drawFont;
    if (index < 0 || (uint32_t)index >= run->dw->font.count) return;
    run->font = &run->dw->font.fonts[index];
    run->sx = xscale * run->font->scaleX;
    run->sy = yscale * run->font->scaleY;
    uint64_t setup = BSProfile_start();
    run->drawable = glResolveFontState(run->gl, run->dw, run->font, &run->fontState);
    BSProfile_end(BS_PERF_TEXT_SETUP, setup);
    run->grouped = glTextRunsEnabled() && !run->font->isSpriteFont;
}

static bool glNativeGlyphResolve(GlNativeGlyphRun* run, uint16_t character, GlNativeGlyph* out) {
    if (!run->drawable || !character || character == '\r' || character == '\n') return false;
    uint64_t prepare = BSProfile_start();
    FontGlyph* glyph = TextUtils_findGlyph(run->font, character);
    bool ok = glyph && glyph->sourceWidth && glyph->sourceHeight &&
        glResolveGlyph(run->gl, run->dw, &run->fontState, glyph, 0.0f,
            -(float)run->font->ascenderOffset, &out->texture, &out->tpag,
            &out->u0, &out->v0, &out->u1, &out->v1, &out->left, &out->top);
    if (ok) {
        out->right = out->left + (float)glyph->sourceWidth;
        out->bottom = out->top + (float)glyph->sourceHeight;
        out->character = character;
    }
    BSProfile_end(BS_PERF_TEXT_PREPARE, prepare);
    return ok;
}

static void glNativeGlyphEnd(GlNativeGlyphRun* run) {
    if (!run->pending) return;
    glEnd();
    PS3_PALETTED_END();
    run->pending = 0;
    if (run->grouped && bsProfileEnabled) ++bsProfile.textRuns;
}

static void glNativeGlyphEmit(GlNativeGlyphRun* run, const GlNativeGlyph* glyph,
    float x, float y, uint32_t top, uint32_t bottom, float alpha, bool byteColor) {
    if (run->pending && run->texture != glyph->texture) {
        glNativeGlyphEnd(run);
        if (bsProfileEnabled) ++bsProfile.fontTextureBreaks;
    }
    if (!run->pending) {
        glBindTexture(GL_TEXTURE_2D, glyph->texture);
        PS3_PALETTED_BEGIN(glyph->tpag);
        glBegin(GL_QUADS);
        run->texture = glyph->texture;
    }
    float left = x + glyph->left * run->sx;
    float right = x + glyph->right * run->sx;
    float ytop = y + glyph->top * run->sy;
    float ybottom = y + glyph->bottom * run->sy;
    if (byteColor) glColor4ub(BGR_R(top), BGR_G(top), BGR_B(top), alpha * 255);
    else glColor4f((float)BGR_R(top) / 255.0f, (float)BGR_G(top) / 255.0f,
        (float)BGR_B(top) / 255.0f, alpha);
    glTexCoord2f(glyph->u0, glyph->v0); glVertex2f(left, ytop);
    glTexCoord2f(glyph->u1, glyph->v0); glVertex2f(right, ytop);
    if (byteColor) glColor4ub(BGR_R(bottom), BGR_G(bottom), BGR_B(bottom), alpha * 255);
    glTexCoord2f(glyph->u1, glyph->v1); glVertex2f(right, ybottom);
    glTexCoord2f(glyph->u0, glyph->v1); glVertex2f(left, ybottom);
    if (bsProfileEnabled) {
        ++bsProfile.textGlyphs;
        ++bsProfile.textUnrotatedGlyphs;
        if (glyph->character >= 128) {
            ++bsProfile.textUnicodeGlyphs;
            if (run->font->glyphsSorted) ++bsProfile.textUnicodeBinaryGlyphs;
        }
    }
    if (++run->pending == 16 || !run->grouped) glNativeGlyphEnd(run);
}

static bool glDrawGlyphRun(Renderer* renderer, const RendererGlyph* glyphs,
    int32_t count, float xscale, float yscale) {
    if (!glNativeGlyphPreflight(renderer, glyphs, count, 1, xscale, yscale)) return false;
    uint64_t started = BSProfile_start();
    if (bsProfileEnabled) bsProfile.textCalls += count;
    GlNativeGlyphRun run;
    glNativeGlyphBegin(&run, renderer, count, xscale, yscale);
    for (int32_t i = 0; i < count; ++i) {
        GlNativeGlyph glyph;
        renderer->drawColor = glyphs[i].color;
        if (glNativeGlyphResolve(&run, glyphs[i].character, &glyph)) {
            glNativeGlyphEmit(&run, &glyph, glyphs[i].x, glyphs[i].y,
                glyphs[i].color, glyphs[i].color, renderer->drawAlpha, false);
        }
    }
    glNativeGlyphEnd(&run);
    BSProfile_end(BS_PERF_TEXT, started);
    return true;
}

static bool glDrawGlyphGlowRun(Renderer* renderer, const RendererGlyph* glyphs,
    int32_t count, const float alpha[3]) {
    if (!alpha || !isfinite(alpha[0]) || !isfinite(alpha[1]) || !isfinite(alpha[2]) ||
        !glNativeGlyphPreflight(renderer, glyphs, count, 9, 1.0f, 1.0f)) return false;
    uint64_t started = BSProfile_start();
    if (bsProfileEnabled) bsProfile.textCalls += (uint64_t)count * 9;
    GlNativeGlyphRun run;
    glNativeGlyphBegin(&run, renderer, count, 1.0f, 1.0f);
    for (int32_t i = 0; i < count; ++i) {
        const RendererGlyph* source = &glyphs[9 * i];
        GlNativeGlyph glyph;
        bool drawable = glNativeGlyphResolve(&run, source->character, &glyph);
        renderer->drawColor = source->color;
        /* Keep glyph/pass order. Regrouping by halo pass changes overlapping
         * translucent text, even when every pass uses the same texture. */
        for (int32_t pass = 0; pass < 9; ++pass) {
            renderer->drawAlpha = alpha[pass == 0 ? 0 : pass <= 4 ? 1 : 2];
            if (drawable) glNativeGlyphEmit(&run, &glyph, source[pass].x, source[pass].y,
                source->color, source->color, renderer->drawAlpha, false);
        }
    }
    glNativeGlyphEnd(&run);
    BSProfile_end(BS_PERF_TEXT, started);
    return true;
}

static bool glDrawGlyphOutlinedRun(Renderer* renderer, const RendererGlyph* glyphs,
    const RendererGlyphOutline* outlines, int32_t count) {
    if ((count && !outlines) ||
        !glNativeGlyphPreflight(renderer, glyphs, count, 2, 1.0f, 1.0f)) return false;
    uint64_t started = BSProfile_start();
    if (bsProfileEnabled) bsProfile.textCalls += (uint64_t)count * 2;
    GlNativeGlyphRun run;
    glNativeGlyphBegin(&run, renderer, count, 1.0f, 1.0f);
    for (int32_t i = 0; i < count; ++i) {
        const RendererGlyph* shadow = &glyphs[2 * i];
        const RendererGlyph* source = shadow + 1;
        const RendererGlyphOutline* outline = &outlines[i];
        GlNativeGlyph glyph;
        bool drawable = glNativeGlyphResolve(&run, source->character, &glyph);
        if (drawable) glNativeGlyphEmit(&run, &glyph, shadow->x, shadow->y,
            shadow->color, outline->ink, outline->tinted ? 0.3f : 1.0f, true);
        if (outline->tinted) {
            if (drawable) glNativeGlyphEmit(&run, &glyph, source->x, source->y,
                source->color, outline->ink, 1.0f, true);
        } else {
            renderer->drawColor = source->color;
            if (drawable) glNativeGlyphEmit(&run, &glyph, source->x, source->y,
                source->color, source->color, renderer->drawAlpha, false);
        }
    }
    glNativeGlyphEnd(&run);
    BSProfile_end(BS_PERF_TEXT, started);
    return true;
}
