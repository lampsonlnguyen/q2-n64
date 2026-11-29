// SPDX-License-Identifier: GPL-2.0-or-later
// Host test for the software rasteriser (src/SysQ2/RendererQ2.cpp): draws fills,
// Gouraud and textured triangles, texture rectangles, depth and blending through the
// same entry points Daedalus' display-list parser uses, then checks pixels.
//   HOST=1 bash tools/build.sh && build/host/raster-test [out.ppm]
#include "Base/Types.h"
#include "SysQ2/RendererQ2.h"
#include "SysQ2/GL.h"
#include "SysQ2/q2_platform.h"

#include "Graphics/NativeTexture.h"
#include "HLEGraphics/RDPStateManager.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

// The front end's hooks, unused here.
void Q2_ShowFrame(const u32 *, int, int) {}
void Q2_EndOfFrame(bool) {}
void Q2_GetN64Pad(u16 *b, s8 *x, s8 *y) { *b = 0; *x = *y = 0; }
void HandleEndOfFrame() {}

namespace
{
int gFailures;

void Expect(bool ok, const char *what)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	gFailures += !ok;
}

u32 Px(int x, int y) { return gQ2Color[y * gQ2Width + x]; }
int R(u32 c) { return (c >> 16) & 255; }
int G(u32 c) { return (c >> 8) & 255; }
int B(u32 c) { return c & 255; }

// Cycle-1 combiner selectors (RendererGL's SprintShader layout), repeated for cycle 2.
u64 MakeMux(u32 a, u32 b, u32 c, u32 d, u32 aa, u32 ab, u32 ac, u32 ad)
{
	u32 mux0 = (a << 20) | (c << 15) | (aa << 12) | (ac << 9) | (a << 5) | c;
	u32 mux1 = (b << 28) | (d << 15) | (ab << 12) | (ad << 9) | (b << 24) | (d << 6) | (aa << 21) | (ab << 3) | (ac << 18) | ad;
	return (u64)mux0 << 32 | mux1;
}
// Selector numbers: RGB a/b (16): 1 tex0, 3 prim, 4 shade, 15 zero; c (32): 1 tex0, 4 shade, 31 zero;
// d (8): 1 tex0, 3 prim, 4 shade, 7 zero. Alpha a/b/d (8): 1 tex0, 3 prim, 4 shade, 6 one, 7 zero;
// alpha c (8): 0 LOD fraction, 1 tex0, 3 prim, 4 shade, 6 primitive LOD fraction, 7 zero.
const u64 kMuxShade = MakeMux(15, 15, 31, 4, 7, 7, 7, 4);
const u64 kMuxTexShade = MakeMux(1, 15, 4, 7, 1, 7, 4, 7);
const u64 kMuxPrim = MakeMux(15, 15, 31, 3, 7, 7, 7, 3);

struct TestRenderer : public RendererQ2
{
	void Setup()
	{
		mN64ToScreenScale = glm::vec2(1.f, 1.f);
		mN64ToScreenTranslate = glm::vec2(0.f, 0.f);
		mTnL.Flags._u32 = 0;
		RestoreRenderStates();
		glViewport(0, 0, gQ2Width, gQ2Height);
	}
	void Mode(u32 cycle, u64 mux)
	{
		gRDPOtherMode._u64 = 0;
		gRDPOtherMode.cycle_type = cycle;
		SetMux(mux);
	}
	void Tri(const DaedalusVtx (&v)[3], bool zbuf = false)
	{
		DaedalusVtx copy[3] = {v[0], v[1], v[2]};
		mTnL.Flags.Zbuffer = zbuf;
		RenderTriangles(copy, 3, !zbuf);
	}
	void BindTexture(std::shared_ptr<CNativeTexture> t, int w, int h)
	{
		mBoundTexture[0] = t;
		mActiveTile[0] = 0;
		mTileTopLeft[0] = TexCoord((s16)0, (s16)0);
		RDP_Tile tile;
		tile.cmd0 = tile.cmd1 = 0;
		tile.tile_idx = 0;
		tile.mask_s = 3; // wraps every 8 texels
		tile.mask_t = 3;
		gRDPStateManager.SetTile(tile);
		RDP_TileSize size;
		size.cmd0 = size.cmd1 = 0;
		size.tile_idx = 0;
		size.right = (w - 1) << 2;
		size.bottom = (h - 1) << 2;
		gRDPStateManager.SetTileSize(size);
	}
};

// Positions are given straight in clip space: the projection is the identity.
DaedalusVtx V(float x, float y, float z, u32 abgr, float s = 0, float t = 0)
{
	return DaedalusVtx(glm::vec3(x, y, z), abgr, glm::vec2(s, t));
}
} // namespace

int main(int argc, char **argv)
{
	Q2_AllocateFrameBuffers(320, 240);
	ScePspFMatrix4 identity = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
	sceGuSetMatrix(GU_PROJECTION, &identity);
	TestRenderer r;
	r.Setup();

	// 1. Fill rectangle (fill mode takes the colour as given, c32 ABGR).
	r.Mode(CYCLE_FILL, 0);
	r.FillRect(glm::vec2(0, 0), glm::vec2(320, 240), 0xff402010);
	Expect(Px(5, 5) == 0x102040 && Px(319, 239) == 0x102040, "fill rectangle covers the screen in its colour");

	// 2. Gouraud triangle, 1-cycle shade only: red, green and blue corners.
	r.Mode(CYCLE_1CYCLE, kMuxShade);
	DaedalusVtx tri[3] = {V(-1, 1, 0, 0xff0000ff), V(1, 1, 0, 0xff00ff00), V(-1, -1, 0, 0xffff0000)};
	r.Tri(tri);
	u32 tl = Px(1, 1), tr = Px(317, 1), bl = Px(1, 237), mid = Px(80, 60);
	Expect(R(tl) > 240 && G(tl) < 16, "top-left corner is red");
	Expect(G(tr) > 230 && R(tr) < 24, "top-right corner is green");
	Expect(B(bl) > 230 && R(bl) < 24, "bottom-left corner is blue");
	Expect(R(mid) > 60 && G(mid) > 60 && B(mid) > 20, "the middle mixes all three");
	Expect(Px(318, 238) == 0x102040, "pixels outside the triangle keep the fill");

	// 3. Depth: a far quad then a nearer one; the far one drawn again must not show through.
	r.Mode(CYCLE_FILL, 0);
	r.FillRect(glm::vec2(0, 0), glm::vec2(320, 240), 0xff000000);
	std::fill(gQ2Depth, gQ2Depth + 320 * 240, (u16)0xffff);
	r.Mode(CYCLE_1CYCLE, kMuxShade);
	gRDPOtherMode.z_cmp = 1;
	gRDPOtherMode.z_upd = 1;
	DaedalusVtx nearq[3] = {V(-0.5f, 0.5f, -0.5f, 0xff00ff00), V(0.5f, 0.5f, -0.5f, 0xff00ff00), V(-0.5f, -0.5f, -0.5f, 0xff00ff00)};
	DaedalusVtx farq[3] = {V(-1, 1, 0.5f, 0xff0000ff), V(1, 1, 0.5f, 0xff0000ff), V(-1, -1, 0.5f, 0xff0000ff)};
	r.Tri(nearq, true);
	r.Tri(farq, true);
	Expect(Px(100, 80) == 0x00ff00, "nearer triangle wins the depth test");
	Expect(Px(20, 10) == 0xff0000, "far triangle fills where nothing is nearer");

	// 4. Texture: an 8x8 checker, modulated by white shade, point sampled and wrapping.
	auto tex = CNativeTexture::Create(8, 8, TexFmt_8888);
	u32 *texels = static_cast<u32 *>(tex->GetData());
	const int stride = (int)tex->GetStride() / 4;
	for (int y = 0; y < 8; ++y)
		for (int x = 0; x < 8; ++x) texels[y * stride + x] = ((x / 4 + y / 4) & 1) ? 0xffffffff : 0xff0000ff;
	r.BindTexture(tex, 8, 8);
	r.Mode(CYCLE_1CYCLE, kMuxTexShade);
	DaedalusVtx ttri[3] = {V(-1, 1, 0, 0xffffffff, 0, 0), V(1, 1, 0, 0xffffffff, 32, 0), V(-1, -1, 0, 0xffffffff, 0, 24)};
	r.Tri(ttri);
	// 320 px across 32 texels: 10 px per texel; texels 0-3 red, 4-7 white, then repeats.
	Expect(Px(5, 2) == 0xff0000, "texel 0 is red");
	Expect(Px(45, 2) == 0xffffff, "texel 4 is white");
	Expect(Px(85, 2) == 0xff0000, "the texture wraps after 8 texels");

	// 5. A 2D textured rectangle (copy mode, as frame-buffer and background ucodes draw): 1:1 texels.
	r.Draw2DTexture(200, 200, 208, 208, 0, 0, 8, 8, tex);
	Expect(Px(201, 201) == 0xff0000 && Px(205, 201) == 0xffffff && Px(205, 205) == 0xff0000,
	       "2D rectangle shows texels 1:1");

	// 6. Alpha blending: half-transparent primitive colour over black.
	r.Mode(CYCLE_FILL, 0);
	r.FillRect(glm::vec2(0, 0), glm::vec2(320, 240), 0xff000000);
	r.Mode(CYCLE_1CYCLE, kMuxPrim);
	gRDPOtherMode.force_bl = 1;
	gRDPOtherMode.blender = 0x0040;   // In * AIn + Mem * 1-A
	r.SetPrimitiveColour(c32(255, 255, 255, 128));
	r.Tri(tri);
	u32 half = Px(10, 10);
	Expect(R(half) > 110 && R(half) < 145, "half alpha blends halfway to black");

	// 7. Alpha C has its own encoding: 6 is PRIM_LOD_FRAC (not 1.0, as in the D slot).
	// Alpha = 1 * prim LOD fraction (a quarter), white over black.
	r.Mode(CYCLE_FILL, 0);
	r.FillRect(glm::vec2(0, 0), glm::vec2(320, 240), 0xff000000);
	r.Mode(CYCLE_1CYCLE, MakeMux(15, 15, 31, 3, 6, 7, 6, 7));
	gRDPOtherMode.force_bl = 1;
	gRDPOtherMode.blender = 0x0040;
	r.SetPrimitiveColour(c32(255, 255, 255, 255));
	r.SetPrimitiveLODFraction(0.25f);
	r.Tri(tri);
	const u32 quarter = Px(10, 10);
	Expect(R(quarter) > 50 && R(quarter) < 80, "alpha C 6 is the primitive LOD fraction");

	if (argc > 1 && !strcmp(argv[1], "--bench"))
	{
		// Throughput: textured, Gouraud, depth-tested, perspective triangles.
		ScePspFMatrix4 persp = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0.5f, 0, 0, 0, 1.5f}};
		sceGuSetMatrix(GU_PROJECTION, &persp);
		r.Mode(CYCLE_1CYCLE, kMuxTexShade);
		gRDPOtherMode.z_cmp = 1;
		gRDPOtherMode.z_upd = 1;
		DaedalusVtx bt[3] = {V(-1.2f, 1.2f, -0.5f, 0xff80c0ff, 0, 0), V(1.2f, 1.2f, 0.5f, 0xffffffff, 64, 0),
		                     V(-1.2f, -1.2f, 0.5f, 0xff4080ff, 0, 48)};
		const int n = 400;
		// --threads [N]: N drawing threads (2 by default), as the player's Drawing setting.
		const int threads = argc > 2 && !strcmp(argv[2], "--threads") ? (argc > 3 ? atoi(argv[3]) : 2) : 0;
		if (threads) Q2_SetThreadedRaster(threads);
		const uint64_t t0 = q2_clock_ns();
		for (int i = 0; i < n; ++i)
		{
			if ((i & 7) == 0) Q2_RasterClearDepth();
			r.Tri(bt, true);
		}
		Q2_RasterFinish();
		const double ms = (q2_clock_ns() - t0) / 1e6;
		printf("%d half-screen triangles (%d drawing threads): %.1f ms, %.1f Mpixel/s\n", n, threads, ms,
		       n * 320.0 * 240 / 2 / (ms * 1000));
		if (threads) Q2_SetThreadedRaster(0);
		return 0;
	}
	if (argc > 1)
	{
		FILE *f = fopen(argv[1], "wb");
		fprintf(f, "P6\n320 240\n255\n");
		for (int i = 0; i < 320 * 240; ++i)
		{
			unsigned char rgb[3] = {(unsigned char)R(gQ2Color[i]), (unsigned char)G(gQ2Color[i]), (unsigned char)B(gQ2Color[i])};
			fwrite(rgb, 1, 3, f);
		}
		fclose(f);
	}
	printf("%s\n", gFailures ? "FAILED" : "all passed");
	return gFailures ? 1 : 0;
}
