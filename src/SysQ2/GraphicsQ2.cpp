// SPDX-License-Identifier: GPL-2.0-or-later
// Graphics context and plugin for the Q2: Daedalus renders into RendererQ2's
// software frame, and each new VI origin shows that frame on the Q2's screen.
// Based on SysGL/Graphics/GraphicsContextGL.cpp and SysGL/HLEGraphics/GraphicsPluginGL.cpp.
#include "Base/Types.h"

#include "SysQ2/GL.h"
#include "SysQ2/RendererQ2.h"
#include "SysQ2/Q2Frontend.h"
#include "SysQ2/q2_platform.h"

#include "Core/Memory.h"
#include "Debug/DBGConsole.h"
#include "Graphics/ColourValue.h"
#include "Graphics/GraphicsContext.h"
#include "HLEGraphics/DLParser.h"
#include "HLEGraphics/GraphicsPlugin.h"
#include "HLEGraphics/TextureCache.h"
#include "Interface/ConfigOptions.h"
#include "Ultra/ultra_R4300.h"
#include "Utility/FramerateLimiter.h"

extern bool gFrameskipActive;

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

bool gFullScreenMode = true;
EFrameskipValue gFrameskipValue = FV_DISABLED;
u32 gVISyncRate = 1500;
bool gTakeScreenshot = false;
bool gTakeScreenshotSS = false;

extern bool CreateRenderer();
extern void DestroyRenderer();

namespace
{
class GraphicsPluginQ2;
GraphicsPluginQ2 *gPluginQ2;
const int kScreenWidth = 320, kScreenHeight = 240;

inline u32 ToXRGB(const c32 &c) { return (u32)c.GetR() << 16 | (u32)c.GetG() << 8 | c.GetB(); }

class GraphicsContextQ2 : public CGraphicsContext
{
public:
	bool Initialise() override
	{
		Q2_AllocateFrameBuffers(kScreenWidth, kScreenHeight);
		return true;
	}
	bool IsInitialised() const override { return gQ2Color != nullptr; }
	void ClearAllSurfaces() override { ClearToBlack(); }
	void ClearToBlack() override
	{
		Q2_RasterClearColour(0);
		ClearZBuffer();
	}
	void ClearZBuffer() override { Q2_RasterClearDepth(); }
	void ClearColBuffer(const c32 &colour) override { Q2_RasterClearColour(ToXRGB(colour)); }
	void ClearColBufferAndDepth(const c32 &colour) override
	{
		ClearColBuffer(colour);
		ClearZBuffer();
	}
	void BeginFrame() override
	{
		glViewport(0, 0, gQ2Width, gQ2Height);
		glScissor(0, 0, gQ2Width, gQ2Height);
	}
	void EndFrame() override {}
	void UpdateFrame(bool) override
	{
		Q2_RasterFinish();
		Q2_ShowFrame(gQ2Color, gQ2Width, gQ2Height);
	}
	void GetScreenSize(u32 *width, u32 *height) const override
	{
		*width = (u32)gQ2Width;
		*height = (u32)gQ2Height;
	}
	void ViewportType(u32 *width, u32 *height) const override { GetScreenSize(width, height); }
	void SetDebugScreenTarget(ETargetSurface) override {}
	void DumpNextScreen() override {}
	void DumpScreenShot() override {}
};

class GraphicsPluginQ2 : public CGraphicsPlugin
{
public:
	~GraphicsPluginQ2() override { if (gPluginQ2 == this) gPluginQ2 = nullptr; }
	bool Initialise()
	{
		return CreateRenderer() && CTextureCache::Create() && DLParser_Initialise();
	}
	bool StartEmulation() override { return true; }
	void ViStatusChanged() override {}
	void ViWidthChanged() override {}
	void ProcessDList() override
	{
		++mDisplayLists;
		mVblsWithoutDisplayList = 0;
		mDrawsWithRsp = true;
		DLParser_Process();
	}

	// Every VI interrupt. A program that draws with the CPU (homebrew, test ROMs, some
	// boot screens) sends no display lists and may never flip: show its buffer anyway.
	void VerticalBlank()
	{
		++mVis;
		// Not for a game that draws with display lists: those land in our own frame, not in
		// RDRAM, so during a loading pause RDRAM holds stale memory (the stripes between
		// scenes). Its last frame stays up instead, as on a real N64.
		if (++mVblsWithoutDisplayList >= 30 && CpuDrawn())
		{
			if ((mVblsWithoutDisplayList & 3) == 0)
			{
				if (!ViBlanked()) ShowCpuFramebuffer(Memory_VI_GetRegister(VI_ORIGIN_REG));
				Q2_EndOfFrame(true);
			}
		}
		else if ((mVblsWithoutDisplayList & 7) == 0)
			Q2_EndOfFrame(false);
	}
	// As GraphicsPluginPSP: a new VI origin is a new frame. Frameskip leaves the next
	// display lists undrawn (DLParser checks gFrameskipActive) while the game runs on.
	void UpdateScreen() override
	{
		u32 current_origin = Memory_VI_GetRegister(VI_ORIGIN_REG);
		if (current_origin == mLastOrigin) return;
		mLastOrigin = current_origin;

		const f32 fsync = FramerateLimiter_GetSync();
		const f32 inv_fsync = fsync > 0.f ? 1.0f / fsync : 1.0f;
		gVISyncRate = std::clamp((u32)(1500.0f * inv_fsync), 1500u, 4000u);

		// A blanked VI (osViBlack, or not set up yet) puts nothing on the TV: show black
		// in place of the frame, whatever the game has drawn or left in RDRAM.
		if (mDisplayLists == 0)
		{
			// A flip with nothing new drawn: a game that draws with display lists keeps its
			// last frame; one that draws with the CPU shows the buffer from RDRAM.
			if (ViBlanked()) { if (ViOn()) ShowBlack(); }
			else if (CpuDrawn()) ShowCpuFramebuffer(current_origin);
			else if (!mDrawsWithRsp && ViOn()) ShowBlack();
		}
		else if (!gFrameskipActive)
		{
			if (ViBlanked()) ShowBlack();
			else CGraphicsContext::Get()->UpdateFrame(false);
		}
		mDisplayLists = 0;
		Q2_EndOfFrame(!gFrameskipActive);

		mOlderSkip = mOldSkip;
		mOldSkip = gFrameskipActive;
		++mFrame;
		switch (gFrameskipValue)
		{
		case FV_DISABLED: gFrameskipActive = false; break;
		case FV_AUTO1: gFrameskipActive = !mOldSkip && fsync < 0.965f; break;
		case FV_AUTO2: gFrameskipActive = (!mOldSkip || !mOlderSkip) && fsync < 0.965f; break;
		default: gFrameskipActive = (mFrame % (gFrameskipValue - 1)) != 0; break;
		}
	}
	void RomClosed() override
	{
		DLParser_Finalise();
		CTextureCache::Destroy();
		DestroyRenderer();
	}

private:
	// A game's first few seconds: until its first display list, black, not RDRAM. A 3D game
	// can turn the VI on and flip before it has drawn anything (Diddy Kong Racing does), and
	// its buffer then holds whatever memory had: a flash of coloured stripes. A program that
	// really draws with the CPU sends no display lists at all, and shows after this.
	static constexpr u32 kCpuGraceVis = 180;   // 3 s at 60 VIs a second
	bool CpuDrawn() const { return !mDrawsWithRsp && mVis >= kCpuGraceVis; }

	// libultra's osViBlack(TRUE) writes 0 to VI_V_START, so the VI sends no picture lines;
	// games use it while booting and between scenes, when the buffer it points at still
	// holds whatever RDRAM had (the garbage seen for a second when a game starts).
	static bool ViBlanked()
	{
		const u32 v = Memory_VI_GetRegister(VI_V_START_REG);
		const u32 start = (v >> 16) & 0x3ff, end = v & 0x3ff;
		return v == 0 || end <= start;
	}
	static bool ViOn()
	{
		const u32 type = Memory_VI_GetRegister(VI_STATUS_REG) & 3;
		return type == 2 || type == 3;
	}
	void ShowBlack()
	{
		Q2_RasterFinish();
		mBlack.resize((size_t)gQ2Width * gQ2Height);   // value-initialised: black
		Q2_ShowFrame(mBlack.data(), gQ2Width, gQ2Height);
	}

	// Frames the CPU wrote straight into RDRAM (homebrew, test ROMs, some menus): show
	// the VI's frame buffer as it stands, scaled to the software frame.
	void ShowCpuFramebuffer(u32 origin)
	{
		const u32 status = Memory_VI_GetRegister(VI_STATUS_REG);
		const u32 type = status & 3;
		const u32 width = Memory_VI_GetRegister(VI_WIDTH_REG) & 0xfff;
		if ((type != 2 && type != 3) || width == 0 || width > 1024) return;
		const u32 height = width <= 320 ? 240 : 480;
		const u32 bpp = type == 3 ? 4 : 2;
		const u32 base = origin & 0x00ffffff;
		if (base + width * height * bpp > gRamSize) return;
		const u8 *ram = g_pu8RamBase;
		Q2_RasterFinish();
		if (const char *dump = getenv("Q2N64_FBDUMP"))
		{
			// Test aid: the VI buffer at its own size, as PPM.
			std::string tmp = std::string(dump) + ".tmp";
			if (FILE *f = fopen(tmp.c_str(), "wb"))
			{
				fprintf(f, "P6\n%u %u\n255\n", width, height);
				for (u32 i = 0; i < width * height; ++i)
				{
					const u32 a = base + i * bpp;
					u8 rgb[3];
					if (bpp == 2)
					{
						const u16 c = *(const u16 *)(ram + (a ^ 2));
						rgb[0] = (u8)(((c >> 11) & 31) << 3); rgb[1] = (u8)(((c >> 6) & 31) << 3); rgb[2] = (u8)(((c >> 1) & 31) << 3);
					}
					else
					{
						const u32 c = *(const u32 *)(ram + a);
						rgb[0] = (u8)(c >> 24); rgb[1] = (u8)(c >> 16); rgb[2] = (u8)(c >> 8);
					}
					fwrite(rgb, 1, 3, f);
				}
				fclose(f);
				rename(tmp.c_str(), dump);
			}
		}
		for (int y = 0; y < gQ2Height; ++y)
		{
			const u32 sy = (u32)y * height / (u32)gQ2Height;
			u32 *dst = gQ2Color + y * gQ2Width;
			for (int x = 0; x < gQ2Width; ++x)
			{
				const u32 sx = (u32)x * width / (u32)gQ2Width;
				const u32 a = base + (sy * width + sx) * bpp;
				if (bpp == 2)
				{
					const u16 c = *(const u16 *)(ram + (a ^ 2));
					const u32 r = (c >> 11) & 31, g = (c >> 6) & 31, b = (c >> 1) & 31;
					dst[x] = (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
				}
				else
				{
					const u32 c = *(const u32 *)(ram + a);   // RGBA
					dst[x] = c >> 8;
				}
			}
		}
		CGraphicsContext::Get()->UpdateFrame(false);
	}

	std::vector<u32> mBlack;
	bool mDrawsWithRsp = false;
	u32 mDisplayLists = 0, mVblsWithoutDisplayList = 0, mVis = 0;
	u32 mLastOrigin = 0, mFrame = 0;
	bool mOldSkip = false, mOlderSkip = false;
};
} // namespace

template <> bool CSingleton<CGraphicsContext>::Create()
{
	mpInstance = std::make_shared<GraphicsContextQ2>();
	return mpInstance->Initialise();
}

CGraphicsPlugin::~CGraphicsPlugin() {}

std::unique_ptr<CGraphicsPlugin> CreateGraphicsPlugin()
{
	auto plugin = std::make_unique<GraphicsPluginQ2>();
	if (!plugin->Initialise()) plugin = nullptr;
	gPluginQ2 = plugin.get();
	return plugin;
}

unsigned gQ2VerticalBlanks;   // VI interrupts so far (60 a second on a real NTSC N64)

void Q2_VerticalBlank()
{
	++gQ2VerticalBlanks;
	// Q2N64_EXIT_AFTER=<VIs>: quit cleanly after that many VIs (used for profiling runs).
	static const unsigned exit_after = [] { const char *e = getenv("Q2N64_EXIT_AFTER"); return e ? (unsigned)atoi(e) : 0u; }();
	if (exit_after && gQ2VerticalBlanks == exit_after)
	{
		fprintf(stderr, "[q2-n64] exiting after %u VIs\n", exit_after);
		if (const char *path = getenv("Q2N64_RAMDUMP"))
		{
			// Debug aid: RDRAM in N64 byte order.
			if (FILE *f = fopen(path, "wb"))
			{
				for (u32 i = 0; i < gRamSize; i += 4)
				{
					const u32 w = *(const u32 *)(g_pu8RamBase + i);
					const u8 be[4] = {(u8)(w >> 24), (u8)(w >> 16), (u8)(w >> 8), (u8)w};
					fwrite(be, 1, 4, f);
				}
				fclose(f);
			}
		}
		q2_quitting = 1;
	}
	if (gPluginQ2 && gGraphicsPlugin.get() == gPluginQ2) gPluginQ2->VerticalBlank();
}
