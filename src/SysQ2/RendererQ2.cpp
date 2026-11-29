// SPDX-License-Identifier: GPL-2.0-or-later
// A software rasteriser for Daedalus' HLE renderer on the Shanling Q2, which has no
// usable 3D GPU. It follows SysGL/HLEGraphics/RendererGL.cpp: the same render state
// (combiner mux, tile clamp/mask/mirror/shift, blender modes, alpha threshold), but
// evaluated per pixel in integer arithmetic instead of a generated GLSL shader.
//
// Triangles arrive already clipped to the view frustum by BaseRenderer, with
// positions to be multiplied by the matrix BaseRenderer hands sceGuSetMatrix().
// 2D primitives (TexRect, FillRect, Draw2DTexture) arrive in screen pixels.
#include "Base/Types.h"

#include "SysQ2/RendererQ2.h"
#include "SysQ2/GL.h"

#include "Core/ROM.h"
#include "Graphics/ColourValue.h"
#include "Graphics/GraphicsContext.h"
#include "Graphics/NativeTexture.h"
#include "HLEGraphics/BaseRenderer.h"
#include "HLEGraphics/RDPStateManager.h"
#include "Interface/Preferences.h"
#include "Ultra/ultra_gbi.h"

#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>

BaseRenderer *gRenderer = nullptr;
static RendererQ2 *gRendererQ2 = nullptr;

// ---- frame buffers, owned here and shown by GraphicsContextQ2 -------------------
u32 *gQ2Color = nullptr;   // XRGB8888
u16 *gQ2Depth = nullptr;   // 0 near .. 0xffff far
int  gQ2Width = 0, gQ2Height = 0;

void Q2_RasterFinish();
void Q2_AllocateFrameBuffers(int w, int h)
{
	Q2_RasterFinish();
	delete[] gQ2Color;
	delete[] gQ2Depth;
	gQ2Width = w;
	gQ2Height = h;
	gQ2Color = new u32[w * h]();
	gQ2Depth = new u16[w * h];
	std::fill(gQ2Depth, gQ2Depth + w * h, 0xffff);
}

// ---- the GL calls BaseRenderer makes ------------------------------------------
namespace
{
struct Rect { int l, t, r, b; };
Rect gViewport = {0, 0, 320, 240};
Rect gScissor = {0, 0, 320, 240};
bool gFlatShade = false;
float gProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

void glEnable(GLenum) {}
void glDisable(GLenum) {}
void glCullFace(GLenum) {}
void Q2_MarkRasterStateDirty();
void glShadeModel(GLenum mode) { gFlatShade = mode == GL_FLAT; Q2_MarkRasterStateDirty(); }
void glFogf(GLenum, GLfloat) {}
void glFogfv(GLenum, const GLfloat *) {}
void glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *) {}
void sceGuFog(float, float, u32) {}
void Q2_BindTexture(const CNativeTexture *) {}

// GL viewport/scissor y is measured from the bottom of the screen.
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
	gViewport = {x, gQ2Height - y - h, x + w, gQ2Height - y};
}
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
	gScissor = {x, gQ2Height - y - h, x + w, gQ2Height - y};
	Q2_MarkRasterStateDirty();
}
void sceGuSetMatrix(EGuMatrixType type, const ScePspFMatrix4 *mtx)
{
	if (type == GU_PROJECTION)
		memcpy(gProjection, mtx->m, sizeof gProjection);
}

// ---- rasteriser state -----------------------------------------------------------
namespace
{
enum { BLEND_OPAQUE, BLEND_ALPHA, BLEND_FADE };

// Combiner sources: one 4-int vector each, per pixel.
enum {
	S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ONE, S_ZERO,
	S_COMBINED_A, S_TEX0_A, S_TEX1_A, S_PRIM_A, S_SHADE_A, S_ENV_A, S_LOD_FRAC, S_PRIM_LOD_FRAC, S_K5,
	S_COUNT
};
const u8 kRGB16[16] = {S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ONE, S_COMBINED_A,
                       S_TEX0_A, S_TEX1_A, S_PRIM_A, S_SHADE_A, S_ENV_A, S_LOD_FRAC, S_PRIM_LOD_FRAC, S_ZERO};
u8 kRGB32[32];
const u8 kRGB8[8] = {S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ONE, S_ZERO};
struct InitTables {
	InitTables()
	{
		for (int i = 0; i < 32; ++i) kRGB32[i] = i < 15 ? kRGB16[i] : S_ZERO;
		kRGB32[15] = S_K5;
	}
} gInitTables;

const s8 kShift[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, -5, -4, -3, -2, -1};

struct TexUnit
{
	const u32 *texels;     // RGBA8888 (0xAABBGGRR)
	int stride;            // in texels
	int wmask, hmask;      // corrected (power of two) size - 1
	int shift_s, shift_t;  // > 0: right shift, < 0: left shift
	int mask_s, mask_t;
	int mirror_s, mirror_t;
	bool clamp_s, clamp_t;
	int tl_s, tl_t, br_s, br_t;   // 10.2 fixed point
};

enum { FAST_NONE, FAST_SHADE, FAST_TEX, FAST_TEX_SHADE, FAST_TEX_SHADE_ATEX };

struct State
{
	int cycle;
	int fast;          // a FAST_* shortcut for the combiner, or FAST_NONE
	u8 rgb[2][4];      // a, b, c, d source indices per cycle
	u8 alpha[2][4];
	int blend;
	bool ztest, zwrite;
	int zbias;
	int alpha_ref;     // pixels with alpha below this are discarded (0: none)
	bool need_tex[2];
	bool bilerp;
	bool persp;        // texture coordinates need perspective division
	int consts[S_COUNT][4];
	TexUnit tex[2];
	bool have_tex[2];
	Rect scissor;      // copied from the GL state when triangles are submitted
	bool flat;
};
State gState;
bool gStateDirty = true;   // gState changed since the rasteriser last received it

inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

inline void Unpack(u32 c, int *o) { o[0] = c & 0xff; o[1] = (c >> 8) & 0xff; o[2] = (c >> 16) & 0xff; o[3] = c >> 24; }

inline int ApplyShift(int coord, int shift) { return shift >= 0 ? coord >> shift : coord << -shift; }

inline int Mask(int c, int mirror, int mask)
{
	if (c & mirror) c = ~c;
	return c & mask;
}

// coord: 10.5 fixed point texture coordinate. Returns a texel (RGBA8888).
inline u32 FetchPoint(const TexUnit &t, int s, int tt)
{
	s = ApplyShift(s, t.shift_s);
	tt = ApplyShift(tt, t.shift_t);
	if (t.clamp_s) s = std::clamp(s, t.tl_s << 3, t.br_s << 3);
	if (t.clamp_t) tt = std::clamp(tt, t.tl_t << 3, t.br_t << 3);
	int u = ((s >> 3) - t.tl_s) >> 2;
	int v = ((tt >> 3) - t.tl_t) >> 2;
	u = Mask(u, t.mirror_s, t.mask_s) & t.wmask;
	v = Mask(v, t.mirror_t, t.mask_t) & t.hmask;
	return t.texels[v * t.stride + u];
}

inline u32 Lerp(u32 a, u32 b, int f)   // f: 0..32
{
	u32 rb_a = a & 0x00ff00ff, g_a = (a >> 8) & 0x00ff00ff;
	u32 rb_b = b & 0x00ff00ff, g_b = (b >> 8) & 0x00ff00ff;
	u32 rb = (rb_a + (((rb_b - rb_a) * f) >> 5)) & 0x00ff00ff;
	u32 g = (g_a + (((g_b - g_a) * f) >> 5)) & 0x00ff00ff;
	return rb | (g << 8);
}

inline u32 FetchBilinear(const TexUnit &t, int s, int tt)
{
	s = ApplyShift(s, t.shift_s);
	tt = ApplyShift(tt, t.shift_t);
	if (t.clamp_s) s = std::clamp(s, t.tl_s << 3, t.br_s << 3);
	if (t.clamp_t) tt = std::clamp(tt, t.tl_t << 3, t.br_t << 3);
	// Sample at texel centres: offset by half a texel (16 in 10.5).
	int rs = s - (t.tl_s << 3) - 16, rt = tt - (t.tl_t << 3) - 16;
	int fs = rs & 31, ft = rt & 31;
	int u0 = rs >> 5, v0 = rt >> 5;
	int u1 = u0 + 1, v1 = v0 + 1;
	if (t.clamp_s) { int maxu = (t.br_s - t.tl_s) >> 2; u0 = std::clamp(u0, 0, maxu); u1 = std::clamp(u1, 0, maxu); }
	if (t.clamp_t) { int maxv = (t.br_t - t.tl_t) >> 2; v0 = std::clamp(v0, 0, maxv); v1 = std::clamp(v1, 0, maxv); }
	u0 = Mask(u0, t.mirror_s, t.mask_s) & t.wmask;
	u1 = Mask(u1, t.mirror_s, t.mask_s) & t.wmask;
	v0 = Mask(v0, t.mirror_t, t.mask_t) & t.hmask;
	v1 = Mask(v1, t.mirror_t, t.mask_t) & t.hmask;
	const u32 *r0 = t.texels + v0 * t.stride, *r1 = t.texels + v1 * t.stride;
	u32 a = Lerp(r0[u0], r0[u1], fs);
	u32 b = Lerp(r1[u0], r1[u1], fs);
	return Lerp(a, b, ft);
}

inline u32 FetchCopy(const TexUnit &t, int s, int tt)
{
	s = ApplyShift(s, t.shift_s);
	tt = ApplyShift(tt, t.shift_t);
	int u = (((s >> 3) - t.tl_s) >> 2) & 0x1fff;
	int v = (((tt >> 3) - t.tl_t) >> 2) & 0x1fff;
	u = Mask(u, t.mirror_s, t.mask_s) & t.wmask;
	v = Mask(v, t.mirror_t, t.mask_t) & t.hmask;
	return t.texels[v * t.stride + u];
}

// A vertex in screen space.
struct SVtx
{
	float x, y, z;     // pixels, depth 0..1
	float w;           // 1/w (1 for 2D)
	float s, t;        // 10.5 texture coordinates, multiplied by 1/w
	float r, g, b, a;  // 0..255
};

std::atomic<int> gTrianglesDrawn;
} // namespace

// ---- pixel pipeline ---------------------------------------------------------------
namespace
{
inline void ShadePixel(const State &st, int (&src)[S_COUNT][4], int x, u32 *cdst, u16 *zdst, int zi,
                       float s, float t, int r, int g, int b, int a)
{
	(void)x;
	if (st.ztest && zi - st.zbias > (int)*zdst) return;
	int out[4];
	if (st.cycle == CYCLE_FILL)
	{
		out[0] = r; out[1] = g; out[2] = b; out[3] = a;
	}
	else if (st.cycle == CYCLE_COPY)
	{
		if (!st.have_tex[0]) return;
		Unpack(FetchCopy(st.tex[0], (int)s, (int)t), out);
	}
	else if (st.fast != FAST_NONE)
	{
		// Common one-cycle combiners, without the general source table.
		int tc[4] = {255, 255, 255, 255};
		if (st.fast != FAST_SHADE)
			Unpack(st.bilerp ? FetchBilinear(st.tex[0], (int)s, (int)t) : FetchPoint(st.tex[0], (int)s, (int)t), tc);
		switch (st.fast)
		{
		case FAST_SHADE: out[0] = r; out[1] = g; out[2] = b; out[3] = a; break;
		case FAST_TEX: out[0] = tc[0]; out[1] = tc[1]; out[2] = tc[2]; out[3] = tc[3]; break;
		case FAST_TEX_SHADE:
			out[0] = (tc[0] * (r + (r >> 7))) >> 8;
			out[1] = (tc[1] * (g + (g >> 7))) >> 8;
			out[2] = (tc[2] * (b + (b >> 7))) >> 8;
			out[3] = (tc[3] * (a + (a >> 7))) >> 8;
			break;
		case FAST_TEX_SHADE_ATEX:
			out[0] = (tc[0] * (r + (r >> 7))) >> 8;
			out[1] = (tc[1] * (g + (g >> 7))) >> 8;
			out[2] = (tc[2] * (b + (b >> 7))) >> 8;
			out[3] = tc[3];
			break;
		}
	}
	else
	{
		int si = (int)s, ti = (int)t;
		if (st.need_tex[0])
		{
			u32 c = st.bilerp ? FetchBilinear(st.tex[0], si, ti) : FetchPoint(st.tex[0], si, ti);
			Unpack(c, src[S_TEX0]);
			int al = src[S_TEX0][3];
			src[S_TEX0_A][0] = src[S_TEX0_A][1] = src[S_TEX0_A][2] = src[S_TEX0_A][3] = al;
		}
		if (st.need_tex[1])
		{
			u32 c = st.bilerp ? FetchBilinear(st.tex[1], si, ti) : FetchPoint(st.tex[1], si, ti);
			Unpack(c, src[S_TEX1]);
			int al = src[S_TEX1][3];
			src[S_TEX1_A][0] = src[S_TEX1_A][1] = src[S_TEX1_A][2] = src[S_TEX1_A][3] = al;
		}
		src[S_SHADE][0] = r; src[S_SHADE][1] = g; src[S_SHADE][2] = b; src[S_SHADE][3] = a;
		src[S_SHADE_A][0] = src[S_SHADE_A][1] = src[S_SHADE_A][2] = src[S_SHADE_A][3] = a;

		const int cycles = st.cycle == CYCLE_2CYCLE ? 2 : 1;
		for (int c = 0; c < cycles; ++c)
		{
			const u8 *rs = st.rgb[c], *as = st.alpha[c];
			// c is taken as 0..256 (255 -> 1.0), so x * 255 stays x.
			for (int ch = 0; ch < 3; ++ch)
			{
				const int c = src[rs[2]][ch];
				out[ch] = clamp255((((src[rs[0]][ch] - src[rs[1]][ch]) * (c + (c >> 7))) >> 8) + src[rs[3]][ch]);
			}
			const int ca = src[as[2]][3];
			out[3] = clamp255((((src[as[0]][3] - src[as[1]][3]) * (ca + (ca >> 7))) >> 8) + src[as[3]][3]);
			if (c + 1 < cycles)
			{
				src[S_COMBINED][0] = out[0]; src[S_COMBINED][1] = out[1]; src[S_COMBINED][2] = out[2];
				src[S_COMBINED][3] = out[3];
				src[S_COMBINED_A][0] = src[S_COMBINED_A][1] = src[S_COMBINED_A][2] = src[S_COMBINED_A][3] = out[3];
				// NB: tex0 becomes tex1 on the second cycle (as RendererGL, after MAME).
				memcpy(src[S_TEX0], src[S_TEX1], sizeof src[S_TEX0]);
				memcpy(src[S_TEX0_A], src[S_TEX1_A], sizeof src[S_TEX0_A]);
			}
		}
	}
	if (out[3] < st.alpha_ref) return;

	u32 d = *cdst;
	int dr = (d >> 16) & 0xff, dg = (d >> 8) & 0xff, db = d & 0xff;
	switch (st.blend)
	{
	case BLEND_ALPHA:
	{
		int al = out[3] + (out[3] >> 7);   // 0..256
		out[0] = dr + (((out[0] - dr) * al) >> 8);
		out[1] = dg + (((out[1] - dg) * al) >> 8);
		out[2] = db + (((out[2] - db) * al) >> 8);
		break;
	}
	case BLEND_FADE:
	{
		int inv = 256 - (out[3] + (out[3] >> 7));
		out[0] = (dr * inv) >> 8;
		out[1] = (dg * inv) >> 8;
		out[2] = (db * inv) >> 8;
		break;
	}
	default:
		break;
	}
	*cdst = (u32)(out[0] << 16 | out[1] << 8 | out[2]);
	if (st.zwrite) *zdst = (u16)zi;
}

// Rasterises one triangle with the top-left fill rule, sampling at pixel centres.
void RasterTriangle(const State &st, const SVtx &a, const SVtx &b, const SVtx &c)
{
	const SVtx *v0 = &a, *v1 = &b, *v2 = &c;
	if (v1->y < v0->y) std::swap(v0, v1);
	if (v2->y < v0->y) std::swap(v0, v2);
	if (v2->y < v1->y) std::swap(v1, v2);

	const float area = (v1->x - v0->x) * (v2->y - v0->y) - (v2->x - v0->x) * (v1->y - v0->y);
	if (!(fabsf(area) > 1e-6f)) return;
	const float inv_area = 1.0f / area;

	const Rect clip = {std::max(st.scissor.l, 0), std::max(st.scissor.t, 0),
	                   std::min(st.scissor.r, gQ2Width), std::min(st.scissor.b, gQ2Height)};
	int y_start = std::max((int)ceilf(v0->y - 0.5f), clip.t);
	int y_end = std::min((int)ceilf(v2->y - 0.5f), clip.b);
	if (y_start >= y_end) return;

	// Plane gradients for each attribute.
	const float dy1 = v1->y - v0->y, dy2 = v2->y - v0->y, dx1 = v1->x - v0->x, dx2 = v2->x - v0->x;
	auto grad = [&](float a0, float a1, float a2, float &ddx, float &ddy) {
		const float d1 = a1 - a0, d2 = a2 - a0;
		ddx = (d1 * dy2 - d2 * dy1) * inv_area;
		ddy = (d2 * dx1 - d1 * dx2) * inv_area;
	};
	float zx, zy, wx, wy, sx, sy, tx, ty, rx, ry, gx, gy, bx, by, ax, ay;
	grad(v0->z, v1->z, v2->z, zx, zy);
	grad(v0->w, v1->w, v2->w, wx, wy);
	grad(v0->s, v1->s, v2->s, sx, sy);
	grad(v0->t, v1->t, v2->t, tx, ty);
	const bool flat = st.flat && st.cycle != CYCLE_FILL;
	if (flat)
	{
		rx = ry = gx = gy = bx = by = ax = ay = 0;
	}
	else
	{
		grad(v0->r, v1->r, v2->r, rx, ry);
		grad(v0->g, v1->g, v2->g, gx, gy);
		grad(v0->b, v1->b, v2->b, bx, by);
		grad(v0->a, v1->a, v2->a, ax, ay);
	}
	const SVtx &cv = flat ? c : *v0;   // GL's provoking vertex is the last one
	const float r0 = flat ? cv.r : v0->r, g0 = flat ? cv.g : v0->g, b0 = flat ? cv.b : v0->b,
	            a0 = flat ? cv.a : v0->a;

	int src[S_COUNT][4];
	memcpy(src, st.consts, sizeof src);

	// area > 0: v1 is right of the long edge v0->v2.
	const bool mid_right = area > 0;
	for (int y = y_start; y < y_end; ++y)
	{
		const float py = y + 0.5f;
		float xl, xr;
		const float xlong = v0->x + (py - v0->y) * (v2->x - v0->x) / (v2->y - v0->y);
		float xshort;
		if (py < v1->y)
			xshort = v0->x + (py - v0->y) * (v1->x - v0->x) / (v1->y - v0->y);
		else
			xshort = v1->x + (py - v1->y) * (v2->x - v1->x) / (v2->y - v1->y);
		if (mid_right) { xl = xlong; xr = xshort; } else { xl = xshort; xr = xlong; }
		int x_start = std::max((int)ceilf(xl - 0.5f), clip.l);
		int x_end = std::min((int)ceilf(xr - 0.5f), clip.r);
		if (x_start >= x_end) continue;

		const float ox = x_start + 0.5f - v0->x, oy = py - v0->y;
		// Depth and colour step in fixed point (8 and 16 fraction bits), which saves the
		// float-to-int conversions per pixel; texture coordinates stay float, with one
		// perspective division per 8-pixel span and linear steps in between.
		const float zf = (v0->z + zx * ox + zy * oy) * 65535.f;
		int z = (int)(std::clamp(zf, 0.f, 65535.f) * 256.f);
		const int dz = (int)(zx * 65535.f * 256.f);
		auto fx16 = [](float v) { return (int)(v * 65536.f); };
		int r = fx16(r0 + rx * ox + ry * oy), g = fx16(g0 + gx * ox + gy * oy);
		int b = fx16(b0 + bx * ox + by * oy), al = fx16(a0 + ax * ox + ay * oy);
		const int dr = fx16(rx), dg = fx16(gx), db = fx16(bx), da = fx16(ax);
		float w = v0->w + wx * ox + wy * oy;
		float s = v0->s + sx * ox + sy * oy;
		float t = v0->t + tx * ox + ty * oy;
		u32 *crow = gQ2Color + y * gQ2Width;
		u16 *zrow = gQ2Depth + y * gQ2Width;
		const bool tex = st.need_tex[0] || st.need_tex[1] || st.cycle == CYCLE_COPY;
		float ss = s, tt = t, dss = 0.f, dtt = 0.f;
		for (int x = x_start; x < x_end;)
		{
			const int span = std::min(8, x_end - x);
			if (tex)
			{
				if (st.persp)
				{
					// Exact coordinates at both ends of the span.
					const float iw0 = 1.0f / w;
					const float w1 = w + wx * span, s1 = s + sx * span, t1 = t + tx * span;
					const float iw1 = 1.0f / w1;
					ss = s * iw0;
					tt = t * iw0;
					const float inv = 1.0f / span;
					dss = (s1 * iw1 - ss) * inv;
					dtt = (t1 * iw1 - tt) * inv;
					w = w1; s = s1; t = t1;
				}
				else
				{
					ss = s; tt = t; dss = sx; dtt = tx;
					s += sx * span; t += tx * span;
				}
			}
			for (int i = 0; i < span; ++i, ++x)
			{
				int zi = z >> 8;
				zi = zi < 0 ? 0 : zi > 65535 ? 65535 : zi;
				ShadePixel(st, src, x, crow + x, zrow + x, zi, ss, tt, clamp255(r >> 16), clamp255(g >> 16),
				           clamp255(b >> 16), clamp255(al >> 16));
				z += dz;
				r += dr; g += dg; b += db; al += da;
				ss += dss; tt += dtt;
			}
		}
	}
	++gTrianglesDrawn;
}
} // namespace

// ---- the raster thread ---------------------------------------------------------------
// With threading on, the emulation thread (CPU, display lists, T&L) only queues
// screen-space triangles, state changes and clears; a second thread rasterises them,
// on the X2000's second core. The queue is a single-producer, single-consumer byte
// ring. Everything that reads or writes the frame directly first calls
// Q2_RasterFinish(), and the textures a queued state points at are kept alive until then.
namespace
{
enum : u8 { CMD_WRAP = 1, CMD_STATE, CMD_TRI, CMD_CLEAR_COLOUR, CMD_CLEAR_DEPTH };
constexpr size_t kRingSize = 1u << 20;
u8 *gRing;
std::atomic<size_t> gRingHead{0}, gRingTail{0};   // bytes written / consumed (monotonic)
std::mutex gRingMutex;
std::condition_variable gRingWake, gRingDrained;
std::atomic<bool> gWorkerSleeping{false}, gWorkerStop{false};
std::thread gWorker;
bool gThreaded;
std::vector<std::shared_ptr<CNativeTexture>> gKeepAlive;

struct TriCmd { SVtx v[3]; };

inline size_t Align8(size_t n) { return (n + 7) & ~size_t(7); }

void ClearColourNow(u32 c) { std::fill(gQ2Color, gQ2Color + gQ2Width * gQ2Height, c); }
void ClearDepthNow() { std::fill(gQ2Depth, gQ2Depth + gQ2Width * gQ2Height, (u16)0xffff); }

void WorkerLoop()
{
	State st{};
	for (;;)
	{
		size_t tail = gRingTail.load(std::memory_order_relaxed);
		size_t head = gRingHead.load(std::memory_order_acquire);
		if (tail == head)
		{
			std::unique_lock<std::mutex> lock(gRingMutex);
			gRingDrained.notify_all();
			gWorkerSleeping.store(true);
			gRingWake.wait(lock, [] {
				return gWorkerStop.load() || gRingHead.load(std::memory_order_acquire) != gRingTail.load(std::memory_order_relaxed);
			});
			gWorkerSleeping.store(false);
			if (gWorkerStop.load() && gRingHead.load() == gRingTail.load()) return;
			continue;
		}
		const u8 *p = gRing + (tail % kRingSize);
		size_t used = 8;
		switch (p[0])
		{
		case CMD_WRAP: used = kRingSize - (tail % kRingSize); break;
		case CMD_STATE: memcpy(&st, p + 8, sizeof st); used = Align8(8 + sizeof st); break;
		case CMD_TRI:
		{
			const TriCmd *t = reinterpret_cast<const TriCmd *>(p + 8);
			RasterTriangle(st, t->v[0], t->v[1], t->v[2]);
			used = Align8(8 + sizeof(TriCmd));
			break;
		}
		case CMD_CLEAR_COLOUR: { u32 c; memcpy(&c, p + 4, 4); ClearColourNow(c); break; }
		case CMD_CLEAR_DEPTH: ClearDepthNow(); break;
		}
		gRingTail.store(tail + used, std::memory_order_release);
	}
}

// Reserves bytes in the ring, waiting for the raster thread when it is full.
u8 *Reserve(size_t bytes)
{
	size_t head = gRingHead.load(std::memory_order_relaxed);
	size_t offset = head % kRingSize;
	if (offset + bytes > kRingSize)
	{
		// No room before the end: mark the rest as skipped and start at the beginning.
		while (head + (kRingSize - offset) - gRingTail.load(std::memory_order_acquire) > kRingSize - 64) std::this_thread::yield();
		gRing[offset] = CMD_WRAP;
		head += kRingSize - offset;
		gRingHead.store(head, std::memory_order_release);
		offset = 0;
	}
	while (head + bytes - gRingTail.load(std::memory_order_acquire) > kRingSize - 64)
	{
		if (gWorkerSleeping.load()) { std::lock_guard<std::mutex> lock(gRingMutex); gRingWake.notify_one(); }
		std::this_thread::yield();
	}
	return gRing + offset;
}

void Commit(size_t bytes)
{
	gRingHead.store(gRingHead.load(std::memory_order_relaxed) + bytes, std::memory_order_release);
	if (gWorkerSleeping.load())
	{
		std::lock_guard<std::mutex> lock(gRingMutex);
		gRingWake.notify_one();
	}
}

void SendState()
{
	gState.scissor = gScissor;
	gState.flat = gFlatShade;
	gStateDirty = false;
	if (!gThreaded) return;
	const size_t bytes = Align8(8 + sizeof(State));
	u8 *p = Reserve(bytes);
	p[0] = CMD_STATE;
	memcpy(p + 8, &gState, sizeof(State));
	Commit(bytes);
}

// The one way triangles leave the emulation thread.
void DrawTriangle(const SVtx &a, const SVtx &b, const SVtx &c)
{
	if (gStateDirty) SendState();
	if (!gThreaded)
	{
		RasterTriangle(gState, a, b, c);
		return;
	}
	const size_t bytes = Align8(8 + sizeof(TriCmd));
	u8 *p = Reserve(bytes);
	p[0] = CMD_TRI;
	TriCmd *t = reinterpret_cast<TriCmd *>(p + 8);
	t->v[0] = a; t->v[1] = b; t->v[2] = c;
	Commit(bytes);
}

void KeepTexture(const std::shared_ptr<CNativeTexture> &t)
{
	if (gThreaded && t && (gKeepAlive.empty() || gKeepAlive.back() != t)) gKeepAlive.push_back(t);
}
} // namespace

void Q2_MarkRasterStateDirty() { gStateDirty = true; }

void Q2_RasterFinish()
{
	if (!gThreaded) return;
	if (gRingHead.load() != gRingTail.load())
	{
		std::unique_lock<std::mutex> lock(gRingMutex);
		gRingWake.notify_one();
		gRingDrained.wait(lock, [] { return gRingHead.load() == gRingTail.load(); });
	}
	gKeepAlive.clear();
}

void Q2_RasterClearColour(u32 xrgb)
{
	if (!gThreaded) { ClearColourNow(xrgb); return; }
	u8 *p = Reserve(8);
	p[0] = CMD_CLEAR_COLOUR;
	memcpy(p + 4, &xrgb, 4);
	Commit(8);
}

void Q2_RasterClearDepth()
{
	if (!gThreaded) { ClearDepthNow(); return; }
	u8 *p = Reserve(8);
	p[0] = CMD_CLEAR_DEPTH;
	Commit(8);
}

void Q2_SetThreadedRaster(bool on)
{
	if (on == gThreaded) return;
	if (on)
	{
		if (!gRing) gRing = static_cast<u8 *>(aligned_alloc(64, kRingSize));
		gRingHead = gRingTail = 0;
		gWorkerStop = false;
		gWorker = std::thread(WorkerLoop);
		gThreaded = true;
	}
	else
	{
		Q2_RasterFinish();
		{
			std::lock_guard<std::mutex> lock(gRingMutex);
			gWorkerStop = true;
			gRingWake.notify_one();
		}
		gWorker.join();
		gThreaded = false;
	}
	gStateDirty = true;
}

// ---- RendererQ2 ---------------------------------------------------------------------
void RendererQ2::RestoreRenderStates()
{
	gFlatShade = false;
	glScissor(0, 0, gQ2Width, gQ2Height);
}

static inline int MakeMask(u32 m) { return m ? (1 << m) - 1 : -1; }
static inline int MakeMirror(u32 mirror, u32 m) { return (mirror && m) ? (1 << m) : 0; }

void RendererQ2::PrepareRenderState(bool disable_zbuffer)
{
	State &st = gState;
	gStateDirty = true;
	if (disable_zbuffer)
	{
		st.ztest = st.zwrite = false;
	}
	else
	{
		st.ztest = ((mTnL.Flags.Zbuffer & gRDPOtherMode.z_cmp) | gRDPOtherMode.z_upd) != 0;
		st.zwrite = gRDPOtherMode.z_upd != 0;
	}
	st.zbias = gRDPOtherMode.zmode == 3 ? 24 : 0;   // decals (RendererGL: glPolygonOffset(-1, -1))
	st.cycle = gRDPOtherMode.cycle_type;

	// Blender (RendererGL::InitBlenderMode).
	st.blend = BLEND_OPAQUE;
	if (st.cycle < CYCLE_COPY && gRDPOtherMode.force_bl)
	{
		u32 blendmode = gRDPOtherMode.blender;
		u32 active = st.cycle == CYCLE_2CYCLE ? blendmode : (blendmode & 0xcccc);
		switch (active)
		{
		case 0x0040: case 0x0050: case 0x0440: case 0x04d0: case 0x0150: case 0x0c18:
		case 0x8410: case 0xc410: case 0xc440: case 0xc810:
			st.blend = BLEND_ALPHA; break;
		case 0x0c40: case 0x0c48: case 0x4c40:
			st.blend = BLEND_FADE; break;
		case 0x0c08: case 0x0f0a: case 0xc800:
			st.blend = BLEND_OPAQUE; break;
		default:
			st.blend = BLEND_OPAQUE; break;
		}
		const bool have_alpha = !gRDPOtherMode.alpha_cvg_sel || gRDPOtherMode.cvg_x_alpha;
		if (st.blend == BLEND_ALPHA && !have_alpha) st.blend = BLEND_OPAQUE;
	}

	// Alpha threshold (RendererGL::MakeShaderConfigFromCurrentState).
	st.alpha_ref = 0;
	if (gRDPOtherMode.alpha_compare == G_AC_THRESHOLD && !gRDPOtherMode.alpha_cvg_sel)
		st.alpha_ref = mBlendColour.GetA();
	else if (gRDPOtherMode.cvg_x_alpha)
		st.alpha_ref = 0x70;
	if (st.cycle == CYCLE_FILL) st.alpha_ref = 0;
	// The GLSL test discards alpha < threshold; a zero threshold keeps everything.
	if (st.alpha_ref == 0) st.alpha_ref = st.blend == BLEND_ALPHA ? 1 : 0;

	st.bilerp = (gRDPOtherMode.text_filt != G_TF_POINT) && gGlobalPreferences.ForceLinearFilter;

	// Combiner (RendererGL's SprintShader).
	u32 mux0 = (u32)(mMux >> 32), mux1 = (u32)mMux;
	st.rgb[0][0] = kRGB16[(mux0 >> 20) & 0x0F];
	st.rgb[0][1] = kRGB16[(mux1 >> 28) & 0x0F];
	st.rgb[0][2] = kRGB32[(mux0 >> 15) & 0x1F];
	st.rgb[0][3] = kRGB8[(mux1 >> 15) & 0x07];
	st.alpha[0][0] = kRGB8[(mux0 >> 12) & 0x07];
	st.alpha[0][1] = kRGB8[(mux1 >> 12) & 0x07];
	st.alpha[0][2] = kRGB8[(mux0 >> 9) & 0x07];
	st.alpha[0][3] = kRGB8[(mux1 >> 9) & 0x07];
	st.rgb[1][0] = kRGB16[(mux0 >> 5) & 0x0F];
	st.rgb[1][1] = kRGB16[(mux1 >> 24) & 0x0F];
	st.rgb[1][2] = kRGB32[mux0 & 0x1F];
	st.rgb[1][3] = kRGB8[(mux1 >> 6) & 0x07];
	st.alpha[1][0] = kRGB8[(mux1 >> 21) & 0x07];
	st.alpha[1][1] = kRGB8[(mux1 >> 3) & 0x07];
	st.alpha[1][2] = kRGB8[(mux1 >> 18) & 0x07];
	st.alpha[1][3] = kRGB8[mux1 & 0x07];

	st.need_tex[0] = st.need_tex[1] = false;
	if (st.cycle == CYCLE_1CYCLE || st.cycle == CYCLE_2CYCLE)
	{
		const int cycles = st.cycle == CYCLE_2CYCLE ? 2 : 1;
		for (int c = 0; c < cycles; ++c)
			for (int i = 0; i < 4; ++i)
			{
				for (u8 s : {st.rgb[c][i], st.alpha[c][i]})
				{
					// In cycle 2, tex0 reads what tex1 fetched.
					if (s == S_TEX0 || s == S_TEX0_A) st.need_tex[c] = true;
					if (s == S_TEX1 || s == S_TEX1_A) st.need_tex[1] = true;
				}
			}
	}

	// Constant sources.
	int(*k)[4] = st.consts;
	memset(k, 0, sizeof st.consts);
	for (int i = 0; i < 4; ++i) k[S_ONE][i] = 255;
	Unpack(mPrimitiveColour.GetColour(), k[S_PRIM]);
	Unpack(mEnvColour.GetColour(), k[S_ENV]);
	for (int i = 0; i < 4; ++i)
	{
		k[S_PRIM_A][i] = k[S_PRIM][3];
		k[S_ENV_A][i] = k[S_ENV][3];
		k[S_PRIM_LOD_FRAC][i] = (int)(mPrimLODFraction * 255.f);
		k[S_COMBINED][i] = i == 3 ? 255 : 0;
		k[S_COMBINED_A][i] = 255;
	}

	// Textures.
	const bool use_t1 = st.cycle == CYCLE_2CYCLE;
	for (u32 i = 0; i < 2; ++i)
	{
		st.have_tex[i] = false;
		if (i == 1 && !use_t1) { st.need_tex[1] = false; continue; }
		const std::shared_ptr<CNativeTexture> &texture = mBoundTexture[i];
		if (!texture || !texture->GetData())
		{
			st.need_tex[i] = false;
			continue;
		}
		TexUnit &t = st.tex[i];
		const u8 tile_idx = mActiveTile[i];
		const RDP_Tile &rdp_tile = gRDPStateManager.GetTile(tile_idx);
		const RDP_TileSize &tile_size = gRDPStateManager.GetTileSize(tile_idx);
		KeepTexture(texture);
		t.texels = static_cast<const u32 *>(texture->GetData());
		t.stride = (int)(texture->GetStride() / 4);
		t.wmask = (int)texture->GetCorrectedWidth() - 1;
		t.hmask = (int)texture->GetCorrectedHeight() - 1;
		t.clamp_s = rdp_tile.clamp_s || rdp_tile.mask_s == 0;
		t.clamp_t = rdp_tile.clamp_t || rdp_tile.mask_t == 0;
		t.shift_s = kShift[rdp_tile.shift_s];
		t.shift_t = kShift[rdp_tile.shift_t];
		t.mirror_s = MakeMirror(rdp_tile.mirror_s, rdp_tile.mask_s);
		t.mirror_t = MakeMirror(rdp_tile.mirror_t, rdp_tile.mask_t);
		t.mask_s = MakeMask(rdp_tile.mask_s);
		t.mask_t = MakeMask(rdp_tile.mask_t);
		t.tl_s = mTileTopLeft[i].s;
		t.tl_t = mTileTopLeft[i].t;
		t.br_s = tile_size.right;
		t.br_t = tile_size.bottom;
		st.have_tex[i] = true;
	}
	if (st.cycle == CYCLE_COPY) st.need_tex[0] = st.have_tex[0];

	// Recognise the commonest one-cycle combiners: X, or X * Y, per colour and alpha.
	st.fast = FAST_NONE;
	if (st.cycle == CYCLE_1CYCLE && !st.need_tex[1])
	{
		auto just = [](const u8 *sel, u8 x) { return sel[0] == S_ZERO && sel[1] == S_ZERO && sel[2] == S_ZERO && sel[3] == x; };
		auto prod = [](const u8 *sel, u8 x, u8 y) {
			return sel[1] == S_ZERO && sel[3] == S_ZERO && ((sel[0] == x && sel[2] == y) || (sel[0] == y && sel[2] == x));
		};
		const u8 *rgb = st.rgb[0], *alpha = st.alpha[0];
		// In alpha slots the sources are the .a of the same S_* indices.
		const bool rgb_shade = just(rgb, S_SHADE), rgb_tex = just(rgb, S_TEX0), rgb_mod = prod(rgb, S_TEX0, S_SHADE);
		const bool a_shade = just(alpha, S_SHADE), a_tex = just(alpha, S_TEX0), a_mod = prod(alpha, S_TEX0, S_SHADE);
		if (rgb_shade && a_shade) st.fast = FAST_SHADE;
		else if (st.need_tex[0] && rgb_tex && a_tex) st.fast = FAST_TEX;
		else if (st.need_tex[0] && rgb_mod && a_mod) st.fast = FAST_TEX_SHADE;
		else if (st.need_tex[0] && rgb_mod && a_tex) st.fast = FAST_TEX_SHADE_ATEX;
	}
}

static inline float Clamp01(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }

void RendererQ2::RenderTriangles(DaedalusVtx *p_vertices, u32 num_vertices, bool disable_zbuffer)
{
	if (mTnL.Flags.Texture)
	{
		UpdateTileSnapshots(mTextureTile);
		if (mTnL.Flags.Light && mTnL.Flags.TexGen)
		{
			if (std::shared_ptr<CNativeTexture> texture = mBoundTexture[0])
			{
				float x = (float)mTileTopLeft[0].s / 4.f;
				float y = (float)mTileTopLeft[0].t / 4.f;
				float w = (float)texture->GetCorrectedWidth();
				float h = (float)texture->GetCorrectedHeight();
				for (u32 i = 0; i < num_vertices; ++i)
				{
					p_vertices[i].Texture.x = (p_vertices[i].Texture.x * w) + x;
					p_vertices[i].Texture.y = (p_vertices[i].Texture.y * h) + y;
				}
			}
		}
	}
	PrepareRenderState(disable_zbuffer);
	gState.persp = true;
	gStateDirty = true;

	// Hack to fix the sun in Zelda OOT/MM (as RendererGL).
	const f32 uv_scale = (g_ROM.ZELDA_HACK && (gRDPOtherMode.L == 0x0c184241)) ? 16.f : 32.f;
	const float *m = gProjection;
	const float vx = (float)gViewport.l, vy = (float)gViewport.t;
	const float vw = (float)(gViewport.r - gViewport.l), vh = (float)(gViewport.b - gViewport.t);

	for (u32 i = 0; i + 2 < num_vertices; i += 3)
	{
		SVtx sv[3];
		bool ok = true;
		for (int k = 0; k < 3; ++k)
		{
			const DaedalusVtx &v = p_vertices[i + k];
			const float px = v.Position.x, py = v.Position.y, pz = v.Position.z;
			const float cx = m[0] * px + m[4] * py + m[8] * pz + m[12];
			const float cy = m[1] * px + m[5] * py + m[9] * pz + m[13];
			const float cz = m[2] * px + m[6] * py + m[10] * pz + m[14];
			const float cw = m[3] * px + m[7] * py + m[11] * pz + m[15];
			if (!(cw > 1e-5f)) { ok = false; break; }
			const float iw = 1.0f / cw;
			SVtx &o = sv[k];
			o.x = vx + (cx * iw + 1.f) * 0.5f * vw;
			o.y = vy + (1.f - cy * iw) * 0.5f * vh;
			o.z = Clamp01((cz * iw + 1.f) * 0.5f);
			o.w = iw;
			o.s = (float)(int)(v.Texture.x * uv_scale) * iw;
			o.t = (float)(int)(v.Texture.y * uv_scale) * iw;
			const u32 col = v.Colour.GetColour();
			o.r = (float)(col & 0xff);
			o.g = (float)((col >> 8) & 0xff);
			o.b = (float)((col >> 16) & 0xff);
			o.a = (float)(col >> 24);
		}
		if (ok) DrawTriangle(sv[0], sv[1], sv[2]);
	}
}

// Draws a screen-space quad: corners (x0,y0) (x1,y0) (x0,y1) (x1,y1) with matching UVs.
void RendererQ2::DrawQuad(float x0, float y0, float x1, float y1, float depth, const TexCoord uv[4], u32 colour)
{
	gState.persp = false;
	gStateDirty = true;
	const float z = Clamp01((depth + 1.f) * 0.5f);
	SVtx v[4];
	const float xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
	for (int i = 0; i < 4; ++i)
	{
		v[i].x = xs[i]; v[i].y = ys[i]; v[i].z = z; v[i].w = 1.f;
		v[i].s = uv[i].s; v[i].t = uv[i].t;
		v[i].r = (float)(colour & 0xff); v[i].g = (float)((colour >> 8) & 0xff);
		v[i].b = (float)((colour >> 16) & 0xff); v[i].a = (float)(colour >> 24);
	}
	DrawTriangle(v[0], v[1], v[2]);
	DrawTriangle(v[1], v[3], v[2]);
}

void RendererQ2::TexRect(u32 tile_idx, const glm::vec2 &xy0, const glm::vec2 &xy1, TexCoord st0, TexCoord st1)
{
	UpdateTileSnapshots(tile_idx);
	PrepareTexRectUVs(&st0, &st1);
	PrepareRenderState(gRDPOtherMode.depth_source ? false : true);
	glm::vec2 screen0, screen1;
	ConvertN64ToScreen(xy0, screen0);
	ConvertN64ToScreen(xy1, screen1);
	const f32 depth = gRDPOtherMode.depth_source ? mPrimDepth : 0.0f;
	const TexCoord uvs[4] = {TexCoord(st0.s, st0.t), TexCoord(st1.s, st0.t), TexCoord(st0.s, st1.t), TexCoord(st1.s, st1.t)};
	DrawQuad(screen0.x, screen0.y, screen1.x, screen1.y, depth, uvs, 0xffffffff);
}

void RendererQ2::TexRectFlip(u32 tile_idx, const glm::vec2 &xy0, const glm::vec2 &xy1, TexCoord st0, TexCoord st1)
{
	UpdateTileSnapshots(tile_idx);
	PrepareTexRectUVs(&st0, &st1);
	PrepareRenderState(gRDPOtherMode.depth_source ? false : true);
	glm::vec2 screen0, screen1;
	ConvertN64ToScreen(xy0, screen0);
	ConvertN64ToScreen(xy1, screen1);
	const f32 depth = gRDPOtherMode.depth_source ? mPrimDepth : 0.0f;
	const TexCoord uvs[4] = {TexCoord(st0.s, st0.t), TexCoord(st0.s, st1.t), TexCoord(st1.s, st0.t), TexCoord(st1.s, st1.t)};
	DrawQuad(screen0.x, screen0.y, screen1.x, screen1.y, depth, uvs, 0xffffffff);
}

void RendererQ2::FillRect(const glm::vec2 &xy0, const glm::vec2 &xy1, u32 color)
{
	PrepareRenderState(gRDPOtherMode.depth_source ? false : true);
	glm::vec2 screen0, screen1;
	ConvertN64ToScreen(xy0, screen0);
	ConvertN64ToScreen(xy1, screen1);
	const f32 depth = gRDPOtherMode.depth_source ? mPrimDepth : 0.0f;
	const TexCoord uvs[4] = {TexCoord((s16)0, (s16)0), TexCoord((s16)0, (s16)0), TexCoord((s16)0, (s16)0), TexCoord((s16)0, (s16)0)};
	DrawQuad(screen0.x, screen0.y, screen1.x, screen1.y, depth, uvs, color);
}

void RendererQ2::Draw2DTexture(f32 x0, f32 y0, f32 x1, f32 y1, f32 u0, f32 v0, f32 u1, f32 v1,
                               std::shared_ptr<CNativeTexture> texture)
{
	if (!texture) return;
	gRDPOtherMode.cycle_type = CYCLE_COPY;
	PrepareRenderState(false);
	State &st = gState;
	KeepTexture(texture);
	TexUnit &t = st.tex[0];
	t.texels = static_cast<const u32 *>(texture->GetData());
	t.stride = (int)(texture->GetStride() / 4);
	t.wmask = (int)texture->GetCorrectedWidth() - 1;
	t.hmask = (int)texture->GetCorrectedHeight() - 1;
	t.shift_s = t.shift_t = 0;
	t.mask_s = t.mask_t = -1;
	t.mirror_s = t.mirror_t = 0;
	t.clamp_s = t.clamp_t = false;
	t.tl_s = t.tl_t = 0;
	st.have_tex[0] = st.need_tex[0] = true;
	st.blend = BLEND_ALPHA;
	st.alpha_ref = 1;
	const TexCoord uvs[4] = {TexCoord(u0, v0), TexCoord(u1, v0), TexCoord(u0, v1), TexCoord(u1, v1)};
	DrawQuad(N64ToScreenX(x0), N64ToScreenY(y0), N64ToScreenX(x1), N64ToScreenY(y1), 0.0f, uvs, 0xffffffff);
}

void RendererQ2::Draw2DTextureR(f32 x0, f32 y0, f32 x1, f32 y1, f32 x2, f32 y2, f32 x3, f32 y3, f32 s, f32 t,
                                std::shared_ptr<CNativeTexture> texture)
{
	if (!texture) return;
	gRDPOtherMode.cycle_type = CYCLE_COPY;
	PrepareRenderState(false);
	State &st = gState;
	KeepTexture(texture);
	TexUnit &tu = st.tex[0];
	tu.texels = static_cast<const u32 *>(texture->GetData());
	tu.stride = (int)(texture->GetStride() / 4);
	tu.wmask = (int)texture->GetCorrectedWidth() - 1;
	tu.hmask = (int)texture->GetCorrectedHeight() - 1;
	tu.shift_s = tu.shift_t = 0;
	tu.mask_s = tu.mask_t = -1;
	tu.mirror_s = tu.mirror_t = 0;
	tu.clamp_s = tu.clamp_t = false;
	tu.tl_s = tu.tl_t = 0;
	st.have_tex[0] = st.need_tex[0] = true;
	st.blend = BLEND_ALPHA;
	st.alpha_ref = 1;
	st.persp = false;
	gStateDirty = true;
	const float xs[4] = {N64ToScreenX(x0), N64ToScreenX(x1), N64ToScreenX(x2), N64ToScreenX(x3)};
	const float ys[4] = {N64ToScreenY(y0), N64ToScreenY(y1), N64ToScreenY(y2), N64ToScreenY(y3)};
	const TexCoord uvs[4] = {TexCoord(0.f, 0.f), TexCoord(s, 0.f), TexCoord(s, t), TexCoord(0.f, t)};
	SVtx v[4];
	for (int i = 0; i < 4; ++i)
	{
		v[i] = SVtx{xs[i], ys[i], 0.5f, 1.f, (float)uvs[i].s, (float)uvs[i].t, 255.f, 255.f, 255.f, 255.f};
	}
	DrawTriangle(v[0], v[1], v[2]);   // fan
	DrawTriangle(v[0], v[2], v[3]);
}

int Q2_TakeTriangleCount()
{
	Q2_RasterFinish();
	return gTrianglesDrawn.exchange(0);
}

bool CreateRenderer()
{
	gRendererQ2 = new RendererQ2();
	gRenderer = gRendererQ2;
	return true;
}

void DestroyRenderer()
{
	Q2_RasterFinish();
	delete gRendererQ2;
	gRendererQ2 = nullptr;
	gRenderer = nullptr;
}
