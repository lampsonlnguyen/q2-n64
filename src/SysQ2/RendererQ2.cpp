// SPDX-License-Identifier: GPL-2.0-or-later
// A software rasteriser for Daedalus' HLE renderer on the Shanling Q2, which has no
// usable 3D GPU. It follows SysGL/HLEGraphics/RendererGL.cpp: the same render state
// (combiner mux, tile clamp/mask/mirror/shift, blender modes, alpha threshold), but
// evaluated in integer arithmetic instead of a generated GLSL shader: each combiner state
// is compiled into a few operations run over runs of pixels (see "pixel pipeline"), on
// one or two drawing threads (see "the raster threads").
//
// Triangles arrive already clipped to the view frustum by BaseRenderer, with
// positions to be multiplied by the matrix BaseRenderer hands sceGuSetMatrix().
// 2D primitives (TexRect, FillRect, Draw2DTexture) arrive in screen pixels.
#include "Base/Types.h"

#include <array>
#include <utility>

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
// Combiner input encodings, per slot, as the RDP defines them (RendererGL's tables use
// one table for A and B and the D table for alpha C, so alpha C's PRIM_LOD_FRAC read as
// 1.0). Noise (RGB A 7), the chroma-key centre and scale (RGB B 6, C 6) and K4 (RGB B 7)
// aren't modelled and read as zero.
const u8 kRGB_A[16] = {S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ONE, S_ZERO,
                       S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO};
const u8 kRGB_B[16] = {S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ZERO, S_ZERO,
                       S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO, S_ZERO};
u8 kRGB_C[32];
const u8 kRGB_C16[16] = {S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ZERO, S_COMBINED_A,
                         S_TEX0_A, S_TEX1_A, S_PRIM_A, S_SHADE_A, S_ENV_A, S_LOD_FRAC, S_PRIM_LOD_FRAC, S_K5};
const u8 kRGB_D[8] = {S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ONE, S_ZERO};
// Alpha A, B and D; in alpha slots each S_* stands for its .a.
const u8 kAlpha_ABD[8] = {S_COMBINED, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_ONE, S_ZERO};
const u8 kAlpha_C[8] = {S_LOD_FRAC, S_TEX0, S_TEX1, S_PRIM, S_SHADE, S_ENV, S_PRIM_LOD_FRAC, S_ZERO};
struct InitTables {
	InitTables()
	{
		for (int i = 0; i < 32; ++i) kRGB_C[i] = i < 16 ? kRGB_C16[i] : S_ZERO;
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

struct State
{
	int cycle;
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
	u32 serial;        // changes with every state sent to the rasteriser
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
// A triangle is drawn a row at a time, in runs of up to kSpan pixels, one stage at a time
// over the whole run: depth test (keeping the pixels that pass), texture fetches, shade,
// the combiner, the alpha test and the blender. Each combiner state is compiled once into
// a few operations on planes of kSpan values, with constant sources folded and
// pass-throughs (X - X, * 0, (A - B) * 1 + B) turned into references, so a pixel pays for
// the arithmetic its combiner needs and not for decoding the combiner. The arithmetic is the
// RDP's as RendererGL does it: clamp((A - B) * (C + C/128) / 256 + D), C in 0..255.
namespace
{
constexpr int kSpan = 64;
constexpr int kConstPlanes = 64;

enum : u8 { OP_GEN, OP_MUL, OP_MULK, OP_LERP, OP_LERPK };

struct Op
{
	u8 kind;
	const int *a, *b, *c, *d;
	int k;      // C + C/128 when C is a constant (OP_MULK, OP_LERPK)
	int *out;
};

// Point sampling, specialised on the tile's clamp and mirror settings and on a power-of-two
// row stride. Same result as FetchPoint: ApplyShift is (c << left) >> right with one of
// them zero, and ((c >> 3) - tl) >> 2 is (c - (tl << 3)) >> 5 for a whole tl.
struct PointSetup
{
	const u32 *texels;
	int ls_s, rs_s, ls_t, rs_t;
	int lo_s, hi_s, lo_t, hi_t;   // clamp bounds (10.5)
	int base_s, base_t;           // tl << 3
	int mir_s, mir_t;             // mirror bit
	int msk_s, msk_t;             // mask & (corrected size - 1)
	int stride, stride_shift;
	int max_u, max_v;             // last texel inside a clamped tile (bilinear)
};

struct IdentityTable
{
	u8 v[kSpan];
	constexpr IdentityTable() : v() { for (int i = 0; i < kSpan; ++i) v[i] = (u8)i; }
};
constexpr IdentityTable kIdentity;

struct RasterCtx;
using PointFn = void (*)(const PointSetup &, const RasterCtx &, int (*)[kSpan], int);
PointFn SetupPoint(const TexUnit &t, PointSetup &p, bool bilinear);

struct RasterCtx
{
	u32 serial = ~0u;           // the State::serial the program was compiled for
	Op ops[8];
	int nops = 0;
	const int *out[4] = {};     // the combined colour's planes, per channel
	bool fetch[2] = {}, copy = false, skip = false, shade_rgb = false, shade_a = false;
	PointSetup point[2];
	PointFn point_fn[2] = {};

	int tex[2][4][kSpan];
	int shade[4][kSpan];
	int scratch[8][kSpan];
	int const_val[kConstPlanes];
	int const_plane[kConstPlanes][kSpan];
	int nconst = 0;
	int si[kSpan], ti[kSpan];   // texture coordinates (10.5) of the run's pixels
	int zi[kSpan];              // depth of the pixels kept
	const u8 *idx = nullptr;    // run offsets of the pixels kept: idx_buf, or kIdentity
	u8 idx_buf[kSpan];
	u8 sel[kSpan];              // after the alpha test
};

const int *ConstPlane(RasterCtx &cx, int v)
{
	for (int i = 0; i < cx.nconst; ++i)
		if (cx.const_val[i] == v) return cx.const_plane[i];
	const int i = cx.nconst++;
	cx.const_val[i] = v;
	std::fill(cx.const_plane[i], cx.const_plane[i] + kSpan, v);
	return cx.const_plane[i];
}

bool IsConst(const RasterCtx &cx, const int *p, int *v)
{
	const int *base = &cx.const_plane[0][0];
	if (p < base || p >= base + kConstPlanes * kSpan) return false;
	*v = *p;
	return true;
}

const int *Emit(RasterCtx &cx, const int *a, const int *b, const int *c, const int *d)
{
	int av, bv, cv, dv;
	const bool ka = IsConst(cx, a, &av), kb = IsConst(cx, b, &bv), kc = IsConst(cx, c, &cv), kd = IsConst(cx, d, &dv);
	if (ka && kb && kc && kd) return ConstPlane(cx, clamp255((((av - bv) * (cv + (cv >> 7))) >> 8) + dv));
	if (a == b || (kc && cv == 0)) return d;          // sources and outputs are all 0..255
	if (kc && cv == 255 && b == d) return a;
	Op &op = cx.ops[cx.nops];
	op.a = a; op.b = b; op.c = c; op.d = d;
	op.k = kc ? cv + (cv >> 7) : 0;
	op.out = cx.scratch[cx.nops];
	if (kb && bv == 0 && kd && dv == 0) op.kind = kc ? OP_MULK : OP_MUL;
	else if (b == d) op.kind = kc ? OP_LERPK : OP_LERP;
	else op.kind = OP_GEN;
	++cx.nops;
	return op.out;
}

void Compile(RasterCtx &cx, const State &st)
{
	cx.serial = st.serial;
	cx.nops = 0;
	if (cx.nconst > kConstPlanes - 32) cx.nconst = 0;   // room for this state's constants
	const int *src[S_COUNT][4];
	for (int s = 0; s < S_COUNT; ++s)
		for (int ch = 0; ch < 4; ++ch) src[s][ch] = ConstPlane(cx, st.consts[s][ch]);
	cx.copy = st.cycle == CYCLE_COPY;
	cx.skip = cx.copy && !st.have_tex[0];
	cx.fetch[0] = cx.copy ? st.have_tex[0] : st.need_tex[0];
	cx.fetch[1] = !cx.copy && st.need_tex[1];
	for (int u = 0; u < 2; ++u)
		if (cx.fetch[u])
			for (int ch = 0; ch < 4; ++ch)
			{
				src[u ? S_TEX1 : S_TEX0][ch] = cx.tex[u][ch];
				src[u ? S_TEX1_A : S_TEX0_A][ch] = cx.tex[u][3];
			}
	for (int ch = 0; ch < 4; ++ch) { src[S_SHADE][ch] = cx.shade[ch]; src[S_SHADE_A][ch] = cx.shade[3]; }
	for (int u = 0; u < 2; ++u)
		cx.point_fn[u] = cx.fetch[u] && !cx.copy ? SetupPoint(st.tex[u], cx.point[u], st.bilerp) : nullptr;

	if (st.cycle == CYCLE_FILL)
		for (int ch = 0; ch < 4; ++ch) cx.out[ch] = cx.shade[ch];
	else if (cx.copy)
		for (int ch = 0; ch < 4; ++ch) cx.out[ch] = cx.tex[0][ch];
	else
	{
		const int cycles = st.cycle == CYCLE_2CYCLE ? 2 : 1;
		for (int c = 0; c < cycles; ++c)
		{
			for (int ch = 0; ch < 4; ++ch)
			{
				const u8 *sel = ch < 3 ? st.rgb[c] : st.alpha[c];
				cx.out[ch] = Emit(cx, src[sel[0]][ch], src[sel[1]][ch], src[sel[2]][ch], src[sel[3]][ch]);
			}
			if (c + 1 < cycles)
			{
				for (int ch = 0; ch < 4; ++ch)
				{
					src[S_COMBINED][ch] = cx.out[ch];
					src[S_COMBINED_A][ch] = cx.out[3];
				}
				// NB: tex0 becomes tex1 on the second cycle (as RendererGL, after MAME).
				memcpy(src[S_TEX0], src[S_TEX1], sizeof src[S_TEX0]);
				memcpy(src[S_TEX0_A], src[S_TEX1_A], sizeof src[S_TEX0_A]);
			}
		}
	}

	// Which shade planes the program reads.
	auto reads = [&](const int *p) {
		for (int ch = 0; ch < 4; ++ch)
			if (cx.out[ch] == p) return true;
		for (int i = 0; i < cx.nops; ++i)
		{
			const Op &op = cx.ops[i];
			if (op.a == p || op.b == p || op.c == p || op.d == p) return true;
		}
		return false;
	};
	cx.shade_rgb = reads(cx.shade[0]) || reads(cx.shade[1]) || reads(cx.shade[2]);
	cx.shade_a = reads(cx.shade[3]);
}

// Runs the combiner over the first m pixels of the planes, rounded up to a multiple of 4
// (the planes hold kSpan values; the extra ones are never read back).
void RunOps(const RasterCtx &cx, int m)
{
	const int n4 = (m + 3) & ~3;
	for (int i = 0; i < cx.nops; ++i)
	{
		const Op &op = cx.ops[i];
		const int *__restrict a = op.a, *__restrict b = op.b, *__restrict c = op.c, *__restrict d = op.d;
		int *__restrict o = op.out;
		switch (op.kind)
		{
		case OP_MULK:
		{
			const int k = op.k;
#pragma clang loop unroll_count(4)
			for (int j = 0; j < n4; ++j) o[j] = (a[j] * k) >> 8;
			break;
		}
		case OP_MUL:
#pragma clang loop unroll_count(4)
			for (int j = 0; j < n4; ++j) o[j] = (a[j] * (c[j] + (c[j] >> 7))) >> 8;
			break;
		case OP_LERPK:
		{
			const int k = op.k;
#pragma clang loop unroll_count(4)
			for (int j = 0; j < n4; ++j) o[j] = (((a[j] - b[j]) * k) >> 8) + b[j];
			break;
		}
		case OP_LERP:
#pragma clang loop unroll_count(4)
			for (int j = 0; j < n4; ++j) o[j] = (((a[j] - b[j]) * (c[j] + (c[j] >> 7))) >> 8) + b[j];
			break;
		default:
#pragma clang loop unroll_count(4)
			for (int j = 0; j < n4; ++j) o[j] = clamp255((((a[j] - b[j]) * (c[j] + (c[j] >> 7))) >> 8) + d[j]);
			break;
		}
	}
}

// The blender and the frame and depth writes.
template <int Blend, bool ZWrite, bool List>
void WriteRun(const RasterCtx &cx, const int *__restrict r, const int *__restrict g, const int *__restrict b,
              const int *__restrict a, u32 *__restrict cdst, u16 *__restrict zdst, int count)
{
	const u8 *__restrict idx = cx.idx, *__restrict sel = cx.sel;
	const int *__restrict zi = cx.zi;
	for (int q = 0; q < count; ++q)
	{
		const int j = List ? sel[q] : q;
		const int k = idx[j];
		int o0 = r[j], o1 = g[j], o2 = b[j];
		if (Blend != BLEND_OPAQUE)
		{
			const u32 d = cdst[k];
			const int dr8 = (d >> 16) & 0xff, dg8 = (d >> 8) & 0xff, db8 = d & 0xff;
			const int oa = a[j];
			if (Blend == BLEND_ALPHA)
			{
				const int f = oa + (oa >> 7);   // 0..256
				o0 = dr8 + (((o0 - dr8) * f) >> 8);
				o1 = dg8 + (((o1 - dg8) * f) >> 8);
				o2 = db8 + (((o2 - db8) * f) >> 8);
			}
			else
			{
				const int inv = 256 - (oa + (oa >> 7));
				o0 = (dr8 * inv) >> 8;
				o1 = (dg8 * inv) >> 8;
				o2 = (db8 * inv) >> 8;
			}
		}
		cdst[k] = (u32)(o0 << 16 | o1 << 8 | o2);
		if (ZWrite) zdst[k] = (u16)zi[j];
	}
}

using WriteFn = void (*)(const RasterCtx &, const int *, const int *, const int *, const int *, u32 *, u16 *, int);
template <int I> constexpr WriteFn WriteFnAt = WriteRun<I % 3, ((I / 3) & 1) != 0, ((I / 6) & 1) != 0>;
template <int... I> constexpr std::array<WriteFn, sizeof...(I)> MakeWriteFns(std::integer_sequence<int, I...>) { return {WriteFnAt<I>...}; }
constexpr auto kWriteFns = MakeWriteFns(std::make_integer_sequence<int, 12>{});

template <int Mode>   // 1: bilinear, 2: copy
void FetchRun(const TexUnit &tu, const RasterCtx &cx, int (*planes)[kSpan], int m)
{
	const TexUnit t = tu;
	int *__restrict p0 = planes[0], *__restrict p1 = planes[1], *__restrict p2 = planes[2], *__restrict p3 = planes[3];
	for (int j = 0; j < m; ++j)
	{
		const int k = cx.idx[j];
		const u32 c = Mode == 1 ? FetchBilinear(t, cx.si[k], cx.ti[k]) : FetchCopy(t, cx.si[k], cx.ti[k]);
		p0[j] = c & 0xff; p1[j] = (c >> 8) & 0xff; p2[j] = (c >> 16) & 0xff; p3[j] = c >> 24;
	}
}

template <bool CS, bool CT, bool MS, bool MT, bool P2>
void FetchPointRun(const PointSetup &ps, const RasterCtx &cx, int (*planes)[kSpan], int m)
{
	const PointSetup p = ps;
	int *__restrict p0 = planes[0], *__restrict p1 = planes[1], *__restrict p2 = planes[2], *__restrict p3 = planes[3];
	const u8 *__restrict idx = cx.idx;
	const int *__restrict si = cx.si, *__restrict ti = cx.ti;
	for (int j = 0; j < m; ++j)
	{
		const int k = idx[j];
		int s = (si[k] << p.ls_s) >> p.rs_s, t = (ti[k] << p.ls_t) >> p.rs_t;
		if (CS) s = s < p.lo_s ? p.lo_s : s > p.hi_s ? p.hi_s : s;
		if (CT) t = t < p.lo_t ? p.lo_t : t > p.hi_t ? p.hi_t : t;
		int u = (s - p.base_s) >> 5, v = (t - p.base_t) >> 5;
		if (MS && (u & p.mir_s)) u = ~u;
		if (MT && (v & p.mir_t)) v = ~v;
		u &= p.msk_s;
		v &= p.msk_t;
		const u32 c = p.texels[(P2 ? v << p.stride_shift : v * p.stride) + u];
		p0[j] = c & 0xff; p1[j] = (c >> 8) & 0xff; p2[j] = (c >> 16) & 0xff; p3[j] = c >> 24;
	}
}

// Bilinear sampling, specialised the same way. Same result as FetchBilinear.
template <bool CS, bool CT, bool MS, bool MT, bool P2>
void FetchBilinearRun(const PointSetup &ps, const RasterCtx &cx, int (*planes)[kSpan], int m)
{
	const PointSetup p = ps;
	int *__restrict p0 = planes[0], *__restrict p1 = planes[1], *__restrict p2 = planes[2], *__restrict p3 = planes[3];
	const u8 *__restrict idx = cx.idx;
	const int *__restrict si = cx.si, *__restrict ti = cx.ti;
	for (int j = 0; j < m; ++j)
	{
		const int k = idx[j];
		int s = (si[k] << p.ls_s) >> p.rs_s, t = (ti[k] << p.ls_t) >> p.rs_t;
		if (CS) s = s < p.lo_s ? p.lo_s : s > p.hi_s ? p.hi_s : s;
		if (CT) t = t < p.lo_t ? p.lo_t : t > p.hi_t ? p.hi_t : t;
		// Sample at texel centres: offset by half a texel (16 in 10.5).
		const int rs = s - p.base_s - 16, rt = t - p.base_t - 16;
		const int fs = rs & 31, ft = rt & 31;
		int u0 = rs >> 5, v0 = rt >> 5, u1 = u0 + 1, v1 = v0 + 1;
		if (CS)
		{
			u0 = u0 < 0 ? 0 : u0 > p.max_u ? p.max_u : u0;
			u1 = u1 < 0 ? 0 : u1 > p.max_u ? p.max_u : u1;
		}
		if (CT)
		{
			v0 = v0 < 0 ? 0 : v0 > p.max_v ? p.max_v : v0;
			v1 = v1 < 0 ? 0 : v1 > p.max_v ? p.max_v : v1;
		}
		if (MS) { if (u0 & p.mir_s) u0 = ~u0; if (u1 & p.mir_s) u1 = ~u1; }
		if (MT) { if (v0 & p.mir_t) v0 = ~v0; if (v1 & p.mir_t) v1 = ~v1; }
		u0 &= p.msk_s; u1 &= p.msk_s; v0 &= p.msk_t; v1 &= p.msk_t;
		const u32 *r0 = p.texels + (P2 ? v0 << p.stride_shift : v0 * p.stride);
		const u32 *r1 = p.texels + (P2 ? v1 << p.stride_shift : v1 * p.stride);
		const u32 c = Lerp(Lerp(r0[u0], r0[u1], fs), Lerp(r1[u0], r1[u1], fs), ft);
		p0[j] = c & 0xff; p1[j] = (c >> 8) & 0xff; p2[j] = (c >> 16) & 0xff; p3[j] = c >> 24;
	}
}

template <int I> constexpr PointFn PointFnAt = FetchPointRun<(I & 1) != 0, (I & 2) != 0, (I & 4) != 0, (I & 8) != 0, (I & 16) != 0>;
template <int... I> constexpr std::array<PointFn, sizeof...(I)> MakePointFns(std::integer_sequence<int, I...>) { return {PointFnAt<I>...}; }
constexpr auto kPointFns = MakePointFns(std::make_integer_sequence<int, 32>{});
template <int I> constexpr PointFn BilinearFnAt = FetchBilinearRun<(I & 1) != 0, (I & 2) != 0, (I & 4) != 0, (I & 8) != 0, (I & 16) != 0>;
template <int... I> constexpr std::array<PointFn, sizeof...(I)> MakeBilinearFns(std::integer_sequence<int, I...>) { return {BilinearFnAt<I>...}; }
constexpr auto kBilinearFns = MakeBilinearFns(std::make_integer_sequence<int, 32>{});

PointFn SetupPoint(const TexUnit &t, PointSetup &p, bool bilinear)
{
	p.texels = t.texels;
	p.ls_s = t.shift_s < 0 ? -t.shift_s : 0; p.rs_s = t.shift_s > 0 ? t.shift_s : 0;
	p.ls_t = t.shift_t < 0 ? -t.shift_t : 0; p.rs_t = t.shift_t > 0 ? t.shift_t : 0;
	p.lo_s = t.tl_s << 3; p.hi_s = t.br_s << 3; p.lo_t = t.tl_t << 3; p.hi_t = t.br_t << 3;
	p.base_s = t.tl_s << 3; p.base_t = t.tl_t << 3;
	p.mir_s = t.mirror_s; p.mir_t = t.mirror_t;
	p.msk_s = t.mask_s & t.wmask; p.msk_t = t.mask_t & t.hmask;
	p.stride = t.stride;
	const bool pow2 = t.stride > 0 && (t.stride & (t.stride - 1)) == 0;
	p.stride_shift = pow2 ? __builtin_ctz(t.stride) : 0;
	p.max_u = (t.br_s - t.tl_s) >> 2;
	p.max_v = (t.br_t - t.tl_t) >> 2;
	return (bilinear ? kBilinearFns : kPointFns)[(t.clamp_s ? 1 : 0) | (t.clamp_t ? 2 : 0) | (t.mirror_s ? 4 : 0) | (t.mirror_t ? 8 : 0) | (pow2 ? 16 : 0)];
}

RasterCtx gCtxMain;
inline bool InBand(int y, int band);

// Rasterises one triangle with the top-left fill rule, sampling at pixel centres.
void RasterTriangle(RasterCtx &cx, const State &st, const SVtx &a, const SVtx &b, const SVtx &c, int band)
{
	if (cx.serial != st.serial) Compile(cx, st);
	if (cx.skip) return;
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

	const bool tex = cx.fetch[0] || cx.fetch[1];
	const int tex_mode = cx.copy ? 2 : st.bilerp ? 1 : 0;
	const int alpha_ref = st.alpha_ref;
	const int *const out_r = cx.out[0], *const out_g = cx.out[1], *const out_b = cx.out[2], *const out_a = cx.out[3];

	// area > 0: v1 is right of the long edge v0->v2.
	const bool mid_right = area > 0;
	for (int y = y_start; y < y_end; ++y)
	{
		if (!InBand(y, band)) { y |= 15; continue; }   // to the end of the other thread's band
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
		// Depth and colour step in fixed point (8 and 16 fraction bits); texture
		// coordinates stay float, with one perspective division per 8-pixel span and
		// linear steps in between.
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
		float ss = s, tt = t, dss = 0.f, dtt = 0.f;
		for (int x0 = x_start; x0 < x_end;)
		{
			const int n = std::min(kSpan, x_end - x0);
			u32 *const cdst = crow + x0;
			u16 *const zdst = zrow + x0;

			// Depth: keep the pixels that pass.
			int m = 0;
			if (st.ztest)
			{
				cx.idx = cx.idx_buf;
				const int zbias = st.zbias;
				for (int k = 0; k < n; ++k, z += dz)
				{
					int zi = z >> 8;
					zi = zi < 0 ? 0 : zi > 65535 ? 65535 : zi;
					if (zi - zbias > (int)zdst[k]) continue;
					cx.idx_buf[m] = (u8)k; cx.zi[m] = zi; ++m;
				}
			}
			else
			{
				// Every pixel is kept; depth is needed only to write it.
				if (st.zwrite)
					for (int k = 0; k < n; ++k, z += dz)
					{
						const int zi = z >> 8;
						cx.zi[k] = zi < 0 ? 0 : zi > 65535 ? 65535 : zi;
					}
				else
					z += dz * n;
				cx.idx = kIdentity.v;
				m = n;
			}

			// Texture coordinates, for the whole run (the steps are cumulative).
			if (tex)
			{
				for (int k = 0; k < n;)
				{
					const int span = std::min(8, n - k);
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
					for (int i = 0; i < span; ++i, ++k)
					{
						cx.si[k] = (int)ss; cx.ti[k] = (int)tt;
						ss += dss; tt += dtt;
					}
				}
			}

			if (m)
			{
				for (int u = 0; u < 2; ++u)
				{
					if (!cx.fetch[u]) continue;
					if (tex_mode < 2) cx.point_fn[u](cx.point[u], cx, cx.tex[u], m);
					else FetchRun<2>(st.tex[u], cx, cx.tex[u], m);
				}
				if (cx.shade_rgb)
					for (int j = 0; j < m; ++j)
					{
						const int k = cx.idx[j];
						cx.shade[0][j] = clamp255((r + dr * k) >> 16);
						cx.shade[1][j] = clamp255((g + dg * k) >> 16);
						cx.shade[2][j] = clamp255((b + db * k) >> 16);
					}
				if (cx.shade_a)
					for (int j = 0; j < m; ++j) cx.shade[3][j] = clamp255((al + da * cx.idx[j]) >> 16);
				RunOps(cx, m);

				// Alpha test.
				const u8 *list = nullptr;
				int count = m;
				if (alpha_ref > 0)
				{
					int q = 0;
					for (int j = 0; j < m; ++j)
						if (out_a[j] >= alpha_ref) cx.sel[q++] = (u8)j;
					list = cx.sel;
					count = q;
				}

				kWriteFns[st.blend + (st.zwrite ? 3 : 0) + (list ? 6 : 0)](cx, out_r, out_g, out_b, out_a, cdst, zdst, count);
			}
			r += dr * n; g += dg * n; b += db * n; al += da * n;
			x0 += n;
		}
	}
	if (band <= 0) ++gTrianglesDrawn;   // counted once with two drawing threads
}
} // namespace

// ---- the raster threads -------------------------------------------------------------
// With threading on, the emulation thread (CPU, display lists, T&L) only queues
// screen-space triangles, state changes and clears, and one or two drawing threads
// rasterise them. With two, as Q2-ClassiCube does it, both read every command and each
// draws its own 16-row bands (rows whose bit 4 is its number), so they seldom write the
// same cache lines and need no locks between them; the X2000's two cores share the
// drawing and the emulation thread between them. The queue is a byte ring with one
// writer and a read position per drawing thread. Everything that reads or writes the
// frame directly first calls Q2_RasterFinish(), and the textures a queued state points
// at are kept alive until then.
namespace
{
enum : u8 { CMD_WRAP = 1, CMD_STATE, CMD_TRI, CMD_CLEAR_COLOUR, CMD_CLEAR_DEPTH };
constexpr size_t kRingSize = 1u << 20;
constexpr int kMaxWorkers = 2;
constexpr size_t kWakeBytes = 8u << 10;   // wake a sleeping drawing thread every this much queued work
u8 *gRing;
alignas(64) std::atomic<size_t> gRingHead{0};   // bytes written (monotonic)
struct alignas(64) WorkerSlot
{
	std::atomic<size_t> tail{0};       // bytes this thread has consumed
	std::atomic<bool> sleeping{false};
};
WorkerSlot gSlots[kMaxWorkers];
size_t gWokenAt;                      // gRingHead when the drawing threads were last woken
std::mutex gRingMutex;
std::condition_variable gRingWake, gRingDrained;
std::atomic<bool> gWorkerStop{false};
std::thread gWorkers[kMaxWorkers];
int gWorkerCount;                     // 0: draw on the emulation thread
bool gThreaded;
std::vector<std::shared_ptr<CNativeTexture>> gKeepAlive;
RasterCtx gCtxWorkers[kMaxWorkers];

struct TriCmd { SVtx v[3]; };

inline size_t Align8(size_t n) { return (n + 7) & ~size_t(7); }

inline bool InBand(int y, int band) { return band < 0 || ((y >> 4) & 1) == band; }

void ClearColourNow(u32 c, int band)
{
	for (int y = 0; y < gQ2Height; ++y)
		if (InBand(y, band)) std::fill(gQ2Color + y * gQ2Width, gQ2Color + (y + 1) * gQ2Width, c);
}
void ClearDepthNow(int band)
{
	for (int y = 0; y < gQ2Height; ++y)
		if (InBand(y, band)) std::fill(gQ2Depth + y * gQ2Width, gQ2Depth + (y + 1) * gQ2Width, (u16)0xffff);
}

bool AllDrained()
{
	const size_t head = gRingHead.load();
	for (int i = 0; i < gWorkerCount; ++i)
		if (gSlots[i].tail.load() != head) return false;
	return true;
}

size_t SlowestTail()
{
	size_t t = gSlots[0].tail.load(std::memory_order_acquire);
	for (int i = 1; i < gWorkerCount; ++i) t = std::min(t, gSlots[i].tail.load(std::memory_order_acquire));
	return t;
}

void WakeWorkers()
{
	gWokenAt = gRingHead.load(std::memory_order_relaxed);
	for (int i = 0; i < gWorkerCount; ++i)
		if (gSlots[i].sleeping.load())
		{
			std::lock_guard<std::mutex> lock(gRingMutex);
			gRingWake.notify_all();
			return;
		}
}

void WorkerLoop(int id)
{
	State st{};
	RasterCtx &cx = gCtxWorkers[id];
	WorkerSlot &me = gSlots[id];
	const int band = gWorkerCount > 1 ? id : -1;
	for (;;)
	{
		const size_t tail = me.tail.load(std::memory_order_relaxed);
		const size_t head = gRingHead.load(std::memory_order_acquire);
		if (tail == head)
		{
			std::unique_lock<std::mutex> lock(gRingMutex);
			me.sleeping.store(true);
			gRingDrained.notify_all();
			gRingWake.wait(lock, [&] { return gWorkerStop.load() || gRingHead.load() != me.tail.load(std::memory_order_relaxed); });
			me.sleeping.store(false);
			if (gWorkerStop.load() && gRingHead.load() == me.tail.load()) return;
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
			RasterTriangle(cx, st, t->v[0], t->v[1], t->v[2], band);
			used = Align8(8 + sizeof(TriCmd));
			break;
		}
		case CMD_CLEAR_COLOUR: { u32 c; memcpy(&c, p + 4, 4); ClearColourNow(c, band); break; }
		case CMD_CLEAR_DEPTH: ClearDepthNow(band); break;
		}
		me.tail.store(tail + used, std::memory_order_release);
	}
}

// Reserves bytes in the ring, waiting for the drawing threads when it is full.
u8 *Reserve(size_t bytes)
{
	size_t head = gRingHead.load(std::memory_order_relaxed);
	size_t offset = head % kRingSize;
	if (offset + bytes > kRingSize)
	{
		// No room before the end: mark the rest as skipped and start at the beginning.
		while (head + (kRingSize - offset) - SlowestTail() > kRingSize - 64)
		{
			WakeWorkers();
			std::this_thread::yield();
		}
		gRing[offset] = CMD_WRAP;
		head += kRingSize - offset;
		gRingHead.store(head);
		offset = 0;
	}
	while (head + bytes - SlowestTail() > kRingSize - 64)
	{
		WakeWorkers();
		std::this_thread::yield();
	}
	return gRing + offset;
}

// Publishes a reserved command. Sleeping drawing threads are woken once enough work has
// queued up (a futex wake per triangle would cost the emulation thread more than the
// triangle), and always by Q2_RasterFinish().
void Commit(size_t bytes)
{
	const size_t head = gRingHead.load(std::memory_order_relaxed) + bytes;
	gRingHead.store(head);
	if (head - gWokenAt >= kWakeBytes) WakeWorkers();
}

void SendState()
{
	gState.scissor = gScissor;
	gState.flat = gFlatShade;
	++gState.serial;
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
		RasterTriangle(gCtxMain, gState, a, b, c, -1);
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
	if (!AllDrained())
	{
		WakeWorkers();
		std::unique_lock<std::mutex> lock(gRingMutex);
		gRingWake.notify_all();
		gRingDrained.wait(lock, [] { return AllDrained(); });
	}
	gKeepAlive.clear();
}

void Q2_RasterClearColour(u32 xrgb)
{
	if (!gThreaded) { ClearColourNow(xrgb, -1); return; }
	u8 *p = Reserve(8);
	p[0] = CMD_CLEAR_COLOUR;
	memcpy(p + 4, &xrgb, 4);
	Commit(8);
}

void Q2_RasterClearDepth()
{
	if (!gThreaded) { ClearDepthNow(-1); return; }
	u8 *p = Reserve(8);
	p[0] = CMD_CLEAR_DEPTH;
	Commit(8);
}

void Q2_SetThreadedRaster(int workers)
{
	workers = std::clamp(workers, 0, kMaxWorkers);
	if (workers == gWorkerCount) return;
	if (gThreaded)
	{
		Q2_RasterFinish();
		{
			std::lock_guard<std::mutex> lock(gRingMutex);
			gWorkerStop = true;
			gRingWake.notify_all();
		}
		for (int i = 0; i < gWorkerCount; ++i) gWorkers[i].join();
		gThreaded = false;
		gWorkerCount = 0;
	}
	if (workers > 0)
	{
		if (!gRing) gRing = static_cast<u8 *>(aligned_alloc(64, kRingSize));
		gRingHead = 0;
		gWokenAt = 0;
		for (auto &slot : gSlots) { slot.tail = 0; slot.sleeping = false; }
		gWorkerStop = false;
		gWorkerCount = workers;
		for (int i = 0; i < workers; ++i) gWorkers[i] = std::thread(WorkerLoop, i);
		gThreaded = true;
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
	st.rgb[0][0] = kRGB_A[(mux0 >> 20) & 0x0F];
	st.rgb[0][1] = kRGB_B[(mux1 >> 28) & 0x0F];
	st.rgb[0][2] = kRGB_C[(mux0 >> 15) & 0x1F];
	st.rgb[0][3] = kRGB_D[(mux1 >> 15) & 0x07];
	st.alpha[0][0] = kAlpha_ABD[(mux0 >> 12) & 0x07];
	st.alpha[0][1] = kAlpha_ABD[(mux1 >> 12) & 0x07];
	st.alpha[0][2] = kAlpha_C[(mux0 >> 9) & 0x07];
	st.alpha[0][3] = kAlpha_ABD[(mux1 >> 9) & 0x07];
	st.rgb[1][0] = kRGB_A[(mux0 >> 5) & 0x0F];
	st.rgb[1][1] = kRGB_B[(mux1 >> 24) & 0x0F];
	st.rgb[1][2] = kRGB_C[mux0 & 0x1F];
	st.rgb[1][3] = kRGB_D[(mux1 >> 6) & 0x07];
	st.alpha[1][0] = kAlpha_ABD[(mux1 >> 21) & 0x07];
	st.alpha[1][1] = kAlpha_ABD[(mux1 >> 3) & 0x07];
	st.alpha[1][2] = kAlpha_C[(mux1 >> 18) & 0x07];
	st.alpha[1][3] = kAlpha_ABD[mux1 & 0x07];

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
