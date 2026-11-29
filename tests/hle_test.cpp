// SPDX-License-Identifier: GPL-2.0-or-later
// End-to-end test of the graphics path without a game: a hand-built F3DEX2 display
// list, task header and microcode version string are put in emulated RDRAM, and the
// graphics plugin runs them through Daedalus' microcode detection, display-list
// parser, T&L, clipping and texture loading into the Q2's software rasteriser.
//   HOST=1 bash tools/build.sh && build/host/hle-test [out.ppm]
//   RASTER_TEST=1 bash tools/build.sh && qemu-mipsel ... build/q2/hle-test
#include "Base/Types.h"
#include "SysQ2/RendererQ2.h"

#include "Core/Memory.h"
#include "Graphics/GraphicsContext.h"
#include "HLEGraphics/GraphicsPlugin.h"
#include "Ultra/ultra_mbi.h"
#include "Ultra/ultra_rcp.h"
#include "Ultra/ultra_sptask.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

static int gShown;
void Q2_ShowFrame(const u32 *, int, int) { ++gShown; }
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

// RDRAM is kept as host-order 32-bit words, as Daedalus stores it.
void W32(u32 addr, u32 v) { *(u32 *)(g_pu8RamBase + addr) = v; }
void W8(u32 addr, u8 v) { g_pu8RamBase[addr ^ 3] = v; }

// RDRAM layout for the test.
const u32 kUcode = 0x1000, kUcodeData = 0x2000, kDList = 0x3000, kVerts = 0x4000, kProj = 0x4100,
          kModel = 0x4200, kViewport = 0x4300, kTexture = 0x4400, kStack = 0x5000,
          kColourImage = 0x100000, kDepthImage = 0x200000;

struct DL
{
	u32 at = kDList;
	void Op(u32 w0, u32 w1) { W32(at, w0); W32(at + 4, w1); at += 8; }
};

// An N64 Mtx: 16.16 fixed point, integer halves first then fractions, row by row.
void WriteMatrix(u32 addr, const float m[4][4])
{
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; c += 2)
		{
			s32 a = (s32)(m[r][c] * 65536.f), b = (s32)(m[r][c + 1] * 65536.f);
			W32(addr + r * 8 + c * 2, ((u32)a & 0xffff0000) | ((u32)b >> 16));
			W32(addr + 32 + r * 8 + c * 2, ((u32)a << 16) | ((u32)b & 0xffff));
		}
}

void WriteVertex(u32 addr, s16 x, s16 y, s16 z, s16 s, s16 t, u32 rgba)
{
	W32(addr + 0, (u32)(u16)x << 16 | (u16)y);
	W32(addr + 4, (u32)(u16)z << 16);
	W32(addr + 8, (u32)(u16)s << 16 | (u16)t);
	W32(addr + 12, rgba);
}
} // namespace

int main(int argc, char **argv)
{
	if (!Memory_Init() || !CGraphicsContext::Create())
	{
		printf("FAIL setup\n");
		return 1;
	}
	gGraphicsPlugin = CreateGraphicsPlugin();
	Expect(gGraphicsPlugin != nullptr, "graphics plugin starts");
	if (!gGraphicsPlugin) return 1;

	// A 320x240 NTSC video mode.
	Memory_VI_SetRegister(VI_WIDTH_REG, 320);
	Memory_VI_SetRegister(VI_X_SCALE_REG, 0x200);
	Memory_VI_SetRegister(VI_Y_SCALE_REG, 0x400);
	Memory_VI_SetRegister(VI_H_START_REG, 0x006c02ec);
	Memory_VI_SetRegister(VI_V_START_REG, 0x002501ff);
	Memory_VI_SetRegister(VI_ORIGIN_REG, kColourImage + 640);

	// The microcode's data segment carries its version string, which is how Daedalus
	// tells F3DEX2 ("fifo") from other microcodes.
	const char *version = "RSP Gfx ucode F3DEX       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo.";
	for (u32 i = 0; version[i]; ++i) W8(kUcodeData + 0x100 + i, (u8)version[i]);

	// Projection: x and y over 100 (w = 100), z passes through.
	const float proj[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 100}};
	const float ident[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
	WriteMatrix(kProj, proj);
	WriteMatrix(kModel, ident);
	// Viewport: scale and translate (10.2 fixed point) to a 320x240 screen.
	W32(kViewport + 0, (640u << 16) | 480u);
	W32(kViewport + 4, (511u << 16));
	W32(kViewport + 8, (640u << 16) | 480u);
	W32(kViewport + 12, (511u << 16));
	// A Gouraud triangle: red top-left, green top-right, blue bottom-left.
	WriteVertex(kVerts + 0, -90, 90, 0, 0, 0, 0xff0000ff);
	WriteVertex(kVerts + 16, 90, 90, 0, 0, 0, 0x00ff00ff);
	WriteVertex(kVerts + 32, -90, -90, 0, 0, 0, 0x0000ffff);
	// A textured quad (two triangles) on the right, with a 16x16 RGBA16 checker.
	WriteVertex(kVerts + 48, 40, -20, 0, 0, 0, 0xffffffff);
	WriteVertex(kVerts + 64, 90, -20, 0, 32 << 5, 0, 0xffffffff);
	WriteVertex(kVerts + 80, 40, -90, 0, 0, 32 << 5, 0xffffffff);
	WriteVertex(kVerts + 96, 90, -90, 0, 32 << 5, 32 << 5, 0xffffffff);
	for (int y = 0; y < 16; ++y)
		for (int x = 0; x < 16; x += 2)
		{
			auto texel = [&](int xx) -> u32 { return ((xx / 8 + y / 8) & 1) ? 0xffff : 0x07c1; }; // white / green
			W32(kTexture + (y * 16 + x) * 2, texel(x) << 16 | texel(x + 1));
		}

	DL dl;
	dl.Op(0xE7000000, 0);                                  // G_RDPPIPESYNC
	dl.Op(0xFF10013F, kColourImage);                       // G_SETCIMG RGBA16, 320 wide
	dl.Op(0xFE000000, kDepthImage);                        // G_SETZIMG
	dl.Op(0xED000000, (320u << 2) << 12 | (240u << 2));    // G_SETSCISSOR 0,0 - 320,240
	dl.Op(0xE3000A01, 0x00300000);                         // cycle type: fill
	dl.Op(0xF7000000, 0x42114211);                         // G_SETFILLCOLOR (grey, RGBA16)
	dl.Op(0xF6000000 | (319u << 14) | (239u << 2), 0);     // G_FILLRECT 0,0 - 319,239
	dl.Op(0xE3000A01, 0x00000000);                         // cycle type: 1-cycle
	dl.Op(0xFCFFFFFF, 0xFFFE793C);                         // G_SETCOMBINE G_CC_SHADE, G_CC_SHADE
	dl.Op(0xD9000000, 0x00200004);                         // G_GEOMETRYMODE: shade, smooth; no cull, no z
	dl.Op(0xDC080008, kViewport);                          // G_MOVEMEM viewport
	dl.Op(0xDA380007, kProj);                              // G_MTX projection, load
	dl.Op(0xDA380003, kModel);                             // G_MTX modelview, load
	// G_TEXTURE comes first: the RSP scales texture coordinates as it loads vertices.
	dl.Op(0xD7000002, 0x80008000);                         // G_TEXTURE on, scale 0.5
	dl.Op(0x01007000 | (7u << 1), kVerts);                 // G_VTX 7 vertices at 0
	dl.Op(0x05000204, 0);                                  // G_TRI1 0 1 2
	// Texture: load a 16x16 RGBA16 block into TMEM, tile 0, modulate by shade.
	dl.Op(0xFD100000, kTexture);                           // G_SETTIMG RGBA16, width 1
	dl.Op(0xF5100000, 0x07000000);                         // G_SETTILE load tile 7 RGBA16
	dl.Op(0xE6000000, 0);                                  // G_RDPLOADSYNC
	dl.Op(0xF3000000, 0x070FF200);                         // G_LOADBLOCK tile 7, 256 texels, dxt 0x200
	dl.Op(0xE7000000, 0);                                  // G_RDPPIPESYNC
	dl.Op(0xF5100800, 0x00010040);                         // G_SETTILE tile 0 RGBA16, 4 words a line, wrap 16
	dl.Op(0xF2000000, 0x0003C03C);                         // G_SETTILESIZE tile 0: 16x16
	dl.Op(0xFC121824, 0xFF33FFFF);                         // G_SETCOMBINE G_CC_MODULATERGBA
	dl.Op(0x05060A08, 0);                                  // G_TRI1 3 5 4
	dl.Op(0x05080A0C, 0);                                  // G_TRI1 4 5 6
	dl.Op(0xE9000000, 0);                                  // G_RDPFULLSYNC
	dl.Op(0xDF000000, 0);                                  // G_ENDDL

	OSTask *task = (OSTask *)(g_pu8SpMemBase + 0x0FC0);
	memset(task, 0, sizeof *task);
	task->t.type = M_GFXTASK;
	task->t.ucode = 0x80000000 | kUcode;
	task->t.ucode_size = 0x1000;
	task->t.ucode_data = 0x80000000 | kUcodeData;
	task->t.ucode_data_size = 0x800;
	task->t.dram_stack = 0x80000000 | kStack;
	task->t.dram_stack_size = 0x400;
	task->t.data_ptr = kDList;   // osSpTaskLoad hands the RSP physical addresses
	task->t.data_size = dl.at - kDList;

	gGraphicsPlugin->ProcessDList();
	Expect(Q2_TakeTriangleCount() == 5, "five triangles reach the rasteriser (fill rectangle, Gouraud, textured quad)");

	Expect(gQ2Width == 320 && gQ2Height == 240, "frame is 320x240");
	const u32 bg = Px(316, 4);
	Expect(R(bg) > 0x30 && R(bg) < 0x50 && R(bg) == G(bg) && G(bg) == B(bg), "fill rectangle clears to grey");
	// Vertex (-90,90) maps to x = 160 - 0.9*160 = 16, y = 120 - 0.9*120 = 12.
	const u32 red = Px(19, 15), green = Px(299, 15), blue = Px(19, 225);
	Expect(R(red) > 200 && G(red) < 50 && B(red) < 50, "triangle's top-left corner is red");
	Expect(G(green) > 200 && R(green) < 60 && B(green) < 50, "triangle's top-right corner is green");
	Expect(B(blue) > 200 && R(blue) < 60 && G(blue) < 50, "triangle's bottom-left corner is blue");
	Expect(Px(300, 130) == bg, "outside the triangle stays grey");
	// Textured quad: x 224..304, y 144..228; texels 0-7 white/green checker.
	const u32 t00 = Px(228, 148), t10 = Px(268, 148), t11 = Px(268, 188);
	Expect(G(t00) > 200 && R(t00) < 40, "texture's first 8x8 block is green");
	Expect(R(t10) > 200 && G(t10) > 200 && B(t10) > 200, "next block across is white");
	Expect(G(t11) > 200 && R(t11) < 40, "diagonal block is green again");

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

	// The same frame at half resolution (the player's Resolution: Half).
	gGraphicsPlugin->RomClosed();
	gGraphicsPlugin.reset();
	Q2_AllocateFrameBuffers(160, 120);
	gGraphicsPlugin = CreateGraphicsPlugin();
	Q2_TakeTriangleCount();
	gGraphicsPlugin->ProcessDList();
	Q2_TakeTriangleCount();
	const u32 hred = Px(10, 7), hgreen = Px(149, 7), htex = Px(114, 74), hbg = Px(158, 2);
	Expect(R(hred) > 200 && G(hred) < 60, "half resolution: red corner at half the coordinates");
	Expect(G(hgreen) > 200 && R(hgreen) < 70, "half resolution: green corner");
	Expect(G(htex) > 200 && R(htex) < 40, "half resolution: texture's first block");
	Expect(R(hbg) == 0x42, "half resolution: background");
	// And with one and two drawing threads (two, in bands, is the player's default on the
	// Q2): the same picture to the pixel.
	const std::vector<u32> single(gQ2Color, gQ2Color + gQ2Width * gQ2Height);
	for (int workers = 1; workers <= 2; ++workers)
	{
		std::fill(gQ2Color, gQ2Color + gQ2Width * gQ2Height, 0u);
		Q2_SetThreadedRaster(workers);
		gGraphicsPlugin->ProcessDList();
		Q2_RasterFinish();
		const bool same = std::equal(single.begin(), single.end(), gQ2Color);
		Expect(same, workers == 1 ? "one drawing thread draws the same picture" : "two drawing threads draw the same picture");
		const int tris = Q2_TakeTriangleCount();
		Expect(tris == 5, workers == 1 ? "one drawing thread draws all five triangles" : "two drawing threads draw all five triangles");
		Q2_SetThreadedRaster(0);
	}
	printf("%s\n", gFailures ? "FAILED" : "all passed");
	return gFailures ? 1 : 0;
}
