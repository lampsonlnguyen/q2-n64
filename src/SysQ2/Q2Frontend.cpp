// SPDX-License-Identifier: GPL-2.0-or-later
// The N64 player's front end on the Shanling Q2 (Q2 Pod card app): the ROM list,
// the in-game menu, the Q2's controls and Q2 Devices controllers, and the main loop
// around Daedalus' System_Open / CPU_Run / System_Close.
#include "Base/Types.h"

#include "SysQ2/Q2Frontend.h"
#include "SysQ2/RendererQ2.h"
#include "SysQ2/q2_platform.h"
#include "SysQ2/Intro.h"
#include "SysQ2/cover.h"

#include "Core/CPU.h"
#include "Core/ROM.h"
#include "Core/Save.h"
#ifdef DAEDALUS_ENABLE_DYNAREC
#include "DynaRec/FragmentCache.h"
#endif
#include "Interface/ConfigOptions.h"
#include "Interface/Preferences.h"
#include "Interface/RomDB.h"
#include "System/SystemInit.h"
#include "Ultra/ultra_os.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <pthread.h>
#include <unistd.h>
#include <ctime>
#include <vector>

#include "SysQ2/font.h"

extern unsigned gQ2VerticalBlanks;   // GraphicsQ2.cpp: VI interrupts so far

namespace fs = std::filesystem;

extern EFrameskipValue gFrameskipValue;
extern bool gFrameskipActive;

namespace
{
// ---- colours (flat, dark, like Q2 Pod's own lists) ----------------------------------
const u32 kBackground = 0x0b0b0d, kPanel = 0x1c1c20, kText = 0xf2f2f2, kDim = 0x8c8c94;
const u32 kAccent = 0x3a7bd5, kAccentText = 0xffffff, kOverlay = 0x2a2a30, kOverlayOn = 0x3a7bd5;
const u32 kCYellow = 0xe6b422;


const int kW = Q2_WIDTH, kH = Q2_HEIGHT;

// The Q2's glass has round corners, about 80 px in radius (Q2-ClassiCube's measure): how far
// from the left or right edge something spanning rows y0..y1 must start to be clear of them.
int CornerInset(int y0, int y1, int margin = 4)
{
	const int r = 80;
	const int dy = std::max(0, r - std::min(y0, kH - y1));
	if (dy == 0) return margin;
	return (int)(r - std::sqrt((double)(r * r - std::min(dy, r) * std::min(dy, r)))) + margin;
}
const int kGameW = 320, kGameH = 240;
int ResolutionWidth();

uint64_t NowMs() { return q2_clock_ns() / 1000000ull; }

// ---- paths and settings -----------------------------------------------------------
fs::path gAppDir, gDataDir, gRomDir, gStateDir;

// Copy missing regular files only; keep originals as recovery backups.
bool ImportTree(const fs::path &src, const fs::path &dst)
{
	if (src == dst) return true;
	std::error_code ec;
	auto status = fs::symlink_status(src, ec);
	if (status.type() == fs::file_type::not_found) return true;
	if (ec || !fs::is_directory(status)) return false;
	fs::create_directories(dst, ec);
	if (ec) return false;
	bool ok = true;
	for (auto it = fs::directory_iterator(src, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
	{
		const auto target = dst / it->path().filename();
		if (it->path().filename().string().size() >= 11 &&
		    it->path().filename().string().substr(it->path().filename().string().size() - 11) == ".import-tmp") continue;
		std::error_code e;
		auto kind = it->symlink_status(e);
		if (e) { ok = false; continue; }
		if (fs::is_directory(kind)) { if (!ImportTree(it->path(), target)) ok = false; continue; }
		if (!fs::is_regular_file(kind)) continue;
		auto existing = fs::symlink_status(target, e);
		if (existing.type() != fs::file_type::not_found) {
			if (e || !fs::is_regular_file(existing)) ok = false;
			continue;
		}
		e.clear();
		auto tmp = target; tmp += ".import-tmp";
		fs::copy_file(it->path(), tmp, fs::copy_options::overwrite_existing, e);
		if (!e) {
			auto size = fs::file_size(tmp, e);
			if (!e && size != fs::file_size(it->path(), e)) e = std::make_error_code(std::errc::io_error);
		}
		if (!e) {
			FILE *f = fopen(tmp.c_str(), "rb+");
			if (!f) e = std::make_error_code(std::errc::io_error);
			else { if (fsync(fileno(f))) e = std::make_error_code(std::errc::io_error); fclose(f); }
		}
		if (!e && !fs::exists(target, e) && !e) fs::rename(tmp, target, e);
		if (e) ok = false;
		std::error_code cleanup;
		fs::remove(tmp, cleanup);
	}
	return ok && !ec;
}

bool ImportSettings(const fs::path &src)
{
	std::error_code ec;
	if (src == gDataDir || fs::exists(gDataDir / "settings.ini", ec)) return !ec;
	auto file = src / "settings.ini";
	auto status = fs::symlink_status(file, ec);
	if (status.type() == fs::file_type::not_found) return true;
	if (ec || !fs::is_regular_file(status)) return false;
	auto tmp = gDataDir / ".settings-import-tmp";
	fs::copy_file(file, tmp, fs::copy_options::overwrite_existing, ec);
	if (!ec) fs::rename(tmp, gDataDir / "settings.ini", ec);
	return !ec;
}

void ImportDeviceData(const fs::path &legacyOverride)
{
	const auto marker = gDataDir / ".shared-roms-imported";
	std::error_code ec;
	if (fs::exists(marker, ec)) return;
	bool ok = true;
	for (const auto &root : {gDataDir, gAppDir, fs::path("/mnt/mmc/.n64"),
	                         fs::path("/mnt/mmc/.emuhub/emus/n64"), legacyOverride})
	{
		if (root.empty()) continue;
		for (const char *name : {"ROMs", "Roms"})
			if (!ImportTree(root / name, gRomDir)) ok = false;
		if (root == gDataDir) continue;
		for (const char *name : {"SaveGames", "SaveStates", "Covers", ".cover-cache"})
			if (!ImportTree(root / name, gDataDir / name)) ok = false;
		if (!ImportSettings(root)) ok = false;
	}
	if (!ImportTree("/mnt/mmc/n64", gRomDir)) ok = false;
	if (ok) { std::ofstream done(marker); done << "1\n"; }
	else fprintf(stderr, "[q2-n64] legacy import incomplete; originals retained\n");
}

struct Settings
{
	int screen = 0;      // 0 original 1:1, 1 large (fit width)
	int filter = 0;      // 0 point, 1 bilinear
	int frameskip = 1;   // FV_DISABLED, FV_AUTO1, FV_AUTO2, FV_1.. (see RomPreferences.h)
	int slot = 0;
	int wheel = 0;       // 0: wheel turns C-left/C-right, 1: wheel steers the stick
	int resolution = 0;  // 0: 320x240, 1: 160x120 (a quarter of the pixels), 2: 240x180 (about half)
	int threads = 2;     // drawing threads: 0 same core as the emulation, 1 second core, 2 both cores
	int show_speed = 0;  // 1: frames drawn per second and emulation speed in a corner
	int view = 0;        // game list: 0 Cover Flow, 1 list
	int cpu = 0;         // 0: dynarec (fast), 1: interpreter (slow, for testing)
	std::string last_rom;
} gSettings;

// The width the game is drawn at (3:4 high).
int ResolutionWidth() { return gSettings.resolution == 1 ? kGameW / 2 : gSettings.resolution == 2 ? kGameW * 3 / 4 : kGameW; }

void LoadSettings()
{
	std::ifstream in(gDataDir / "settings.ini");
	std::string line;
	while (std::getline(in, line))
	{
		auto eq = line.find('=');
		if (eq == std::string::npos) continue;
		std::string k = line.substr(0, eq), v = line.substr(eq + 1);
		int n = atoi(v.c_str());
		if (k == "screen") gSettings.screen = std::clamp(n, 0, 1);
		else if (k == "filter") gSettings.filter = std::clamp(n, 0, 1);
		else if (k == "view") gSettings.view = std::clamp(n, 0, 1);
		else if (k == "cpu") gSettings.cpu = std::clamp(n, 0, 1);
		else if (k == "frameskip") gSettings.frameskip = std::clamp(n, 0, 4);
		else if (k == "slot") gSettings.slot = std::clamp(n, 0, 9);
		else if (k == "wheel") gSettings.wheel = std::clamp(n, 0, 1);
		else if (k == "resolution") gSettings.resolution = std::clamp(n, 0, 2);
		else if (k == "drawing") gSettings.threads = std::clamp(n, 0, 2);
		else if (k == "threads") gSettings.threads = n ? 2 : 0;   // before 0.2: 0 same core, 1 second core
		else if (k == "speed") gSettings.show_speed = std::clamp(n, 0, 1);
		else if (k == "last") gSettings.last_rom = v;
	}
}

void SaveSettings()
{
	std::ofstream out(gDataDir / "settings.ini", std::ios::trunc);
	out << "screen=" << gSettings.screen << "\nfilter=" << gSettings.filter << "\nframeskip=" << gSettings.frameskip
	    << "\nslot=" << gSettings.slot << "\nwheel=" << gSettings.wheel << "\nresolution=" << gSettings.resolution << "\ndrawing=" << gSettings.threads << "\nspeed=" << gSettings.show_speed << "\nview=" << gSettings.view << "\ncpu=" << gSettings.cpu << "\nlast=" << gSettings.last_rom << "\n";
}

void ApplySettings()
{
	int workers = gSettings.threads;
	if (getenv("Q2N64_NOTHREADS")) workers = 0;
	if (const char *w = getenv("Q2N64_WORKERS")) workers = atoi(w);
	Q2_SetThreadedRaster(workers);
	gFrameskipValue = (EFrameskipValue)gSettings.frameskip;
	gGlobalPreferences.ForceLinearFilter = gSettings.filter != 0;
}

// ---- drawing ------------------------------------------------------------------------
u32 *gCanvas;

inline u32 Mix(u32 a, u32 b, unsigned w)   // w: 0..256, weight of b
{
	u32 rb = ((a & 0xff00ff) * (256 - w) + (b & 0xff00ff) * w) >> 8;
	u32 g = ((a & 0x00ff00) * (256 - w) + (b & 0x00ff00) * w) >> 8;
	return (rb & 0xff00ff) | (g & 0x00ff00);
}

void FillRect(int x, int y, int w, int h, u32 c, unsigned alpha = 256)
{
	int x0 = std::max(x, 0), y0 = std::max(y, 0), x1 = std::min(x + w, kW), y1 = std::min(y + h, kH);
	for (int yy = y0; yy < y1; ++yy)
	{
		u32 *row = gCanvas + yy * kW;
		for (int xx = x0; xx < x1; ++xx) row[xx] = alpha >= 256 ? c : Mix(row[xx], c, alpha);
	}
}

void FillRound(int x, int y, int w, int h, int r, u32 c, unsigned alpha = 256)
{
	r = std::min({r, w / 2, h / 2});
	for (int yy = 0; yy < h; ++yy)
	{
		int inset = 0;
		int dy = yy < r ? r - yy : (yy >= h - r ? yy - (h - r - 1) : 0);
		if (dy) inset = r - (int)sqrtf((float)(r * r - dy * dy));
		FillRect(x + inset, y + yy, w - 2 * inset, 1, c, alpha);
	}
}

void FillCircle(int cx, int cy, int r, u32 c, unsigned alpha = 256) { FillRound(cx - r, cy - r, 2 * r, 2 * r, r, c, alpha); }

int GlyphIndex(unsigned char ch) { return ch < 32 || ch > 126 ? '?' - 32 : ch - 32; }

template <int H, int S>
void DrawGlyph(int x, int y, const unsigned char (&mask)[H][S], u32 ink, int right)
{
	for (int row = 0; row < H; ++row)
	{
		int yy = y + row;
		if (yy < 0 || yy >= kH) continue;
		for (int col = 0; col < S * 2; ++col)
		{
			int xx = x + col;
			if (xx < 0 || xx >= right || xx >= kW) continue;
			unsigned a = (mask[row][col / 2] >> (4 * (col & 1))) & 15u;
			if (!a) continue;
			u32 *p = gCanvas + yy * kW + xx;
			*p = a == 15 ? ink : Mix(*p, ink, a * 17);
		}
	}
}

// size 16 or 20. Returns the text width.
int TextWidth(const char *s, int size)
{
	const unsigned char *adv = size >= 20 ? advance_20 : advance;
	int w = 0;
	for (; *s; ++s) w += adv[GlyphIndex((unsigned char)*s)];
	return w;
}

void Text(int x, int y, const char *s, u32 ink, int size = 16, int right = kW)
{
	for (; *s; ++s)
	{
		int g = GlyphIndex((unsigned char)*s);
		int adv = size >= 20 ? advance_20[g] : advance[g];
		if (x + adv > right) break;
		if (size >= 20) DrawGlyph(x, y, glyphs_20[g], ink, right);
		else DrawGlyph(x, y, glyphs[g], ink, right);
		x += adv;
	}
}

void TextCentred(int cx, int y, const char *s, u32 ink, int size = 16)
{
	Text(cx - TextWidth(s, size) / 2, y, s, ink, size);
}

// ---- input -----------------------------------------------------------------------
enum { K_RETURN, K_PLAY, K_PREV, K_NEXT, K_CENTRE, K_COUNT };

struct Input
{
	bool key[K_COUNT] = {};
	uint64_t key_down_at[K_COUNT] = {};
	unsigned pressed = 0, released = 0;   // edges since the last Take (bits of K_*)
	int wheel = 0;                        // travel since the last Take
	// touch
	bool touching = false;
	int tx = 0, ty = 0, tx0 = 0, ty0 = 0;
	bool tap = false;                     // a touch went up since the last Take
	int tap_x = 0, tap_y = 0;
	bool touch_began = false;
	// controller
	unsigned pad = 0, pad_pressed = 0;
	bool pad_connected = false, touch_override = false;
	int lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
	uint64_t pad_seen_ms = 0;
	// wheel as C-buttons / stick
	int wheel_dir = 0;
	int wheel_acc = 0;     // menu travel not yet turned into steps
	uint64_t wheel_until = 0;
	float wheel_stick = 0.f;
} gIn;

volatile bool gGameRunning;
bool gMenuRequested, gMenuClose, gInMenu;
bool HitsTouchMenu(int x, int y);

// The touch controls follow what was used last: a controller's report hides them, Devices'
// disconnect line ("p 0 0 0 0 0 0 0") or a touch on the screen shows them again. Reports come only
// when something changes, so an idle controller sends nothing for as long as it lies there.
bool PadPresent() { return gIn.pad_connected && !gIn.touch_override; }

int KeyId(int code)
{
	switch (code)
	{
	case Q2_KEY_RETURN: return K_RETURN;
	case Q2_KEY_PLAY: return K_PLAY;
	case Q2_KEY_PREVIOUS: case 172: return K_PREV;
	case Q2_KEY_NEXT: case 173: return K_NEXT;
	case Q2_KEY_CENTRE: return K_CENTRE;
	}
	return -1;
}

void PumpEvents()
{
	Q2Event e;
	const uint64_t now = NowMs();
	while (q2_event(&e))
	{
		switch (e.kind)
		{
		case 'k':
		{
			int id = KeyId(e.x);
			if (id < 0) break;
			bool down = e.action == 'd';
			if (down && !gIn.key[id]) { gIn.pressed |= 1u << id; gIn.key_down_at[id] = now; }
			if (!down && gIn.key[id]) gIn.released |= 1u << id;
			gIn.key[id] = down;
			break;
		}
		case 'w':
			gIn.wheel += e.x;
			break;
		case 't':
			if (e.action == 'd' && gIn.pad_connected && !gIn.touch_override)
			{
				// A touch with a controller connected: show the touch controls (this touch
				// only brings them up) until the controller is used again.
				gIn.touch_override = true;
				printf("[q2-n64] screen touched: touch controls shown\n");
				q2_touch_activity();
				break;
			}
			if (e.action == 'd')
			{
				// The touch MENU button opens the menu on the press itself, however short.
				if (gGameRunning && HitsTouchMenu(e.x, e.y))
				{
					if (gInMenu) gMenuClose = true;   // MENU again closes the menu
					else gMenuRequested = true;
				}
				gIn.touching = true;
				gIn.touch_began = true;
				gIn.tx = gIn.tx0 = e.x;
				gIn.ty = gIn.ty0 = e.y;
			}
			else if (e.action == 'm' && gIn.touching)
			{
				gIn.tx = e.x;
				gIn.ty = e.y;
			}
			else if (e.action == 'u' && gIn.touching)
			{
				gIn.touching = false;
				gIn.tap = true;
				gIn.tap_x = e.x >= 0 ? e.x : gIn.tx;
				gIn.tap_y = e.y >= 0 ? e.y : gIn.ty;
			}
			q2_touch_activity();
			break;
		case 'p':
		{
			const Q2Pad *p = q2_pad();
			gIn.pad_pressed |= p->buttons & ~gIn.pad;
			gIn.pad = p->buttons;
			gIn.lx = p->lx; gIn.ly = p->ly; gIn.rx = p->rx; gIn.ry = p->ry; gIn.lt = p->lt; gIn.rt = p->rt;
			if (p->connected) gIn.pad_seen_ms = now;
			if (p->connected && gIn.touch_override)
			{
				gIn.touch_override = false;
				printf("[q2-n64] controller used: touch controls hidden\n");
			}
			if (p->connected != gIn.pad_connected)
			{
				gIn.pad_connected = p->connected;
				printf("[q2-n64] controller %s\n", p->connected ? "connected: touch controls hidden" : "disconnected");
			}
			break;
		}
		}
	}
	q2_audio_service();
}

// Menu navigation from any source: +1/-1 steps, select, back.
struct Nav { int step = 0; bool select = false, back = false, x = false; bool tap = false; int tap_x = 0, tap_y = 0; };

uint64_t gNavRepeatAt;
Nav TakeNav()
{
	Nav n;
	const uint64_t now = NowMs();
	// The wheel: Q2 Pod sends 200 units a turn, positive anticlockwise. Clockwise moves
	// down the list, as on an iPod; about 12 steps a turn, and a reversal steps at once.
	if (gIn.wheel)
	{
		if ((gIn.wheel > 0) != (gIn.wheel_acc > 0)) gIn.wheel_acc = 0;
		gIn.wheel_acc += gIn.wheel;
		gIn.wheel = 0;
	}
	while (gIn.wheel_acc >= 16) { --n.step; gIn.wheel_acc -= 16; }
	while (gIn.wheel_acc <= -16) { ++n.step; gIn.wheel_acc += 16; }
	if (gIn.pressed & (1u << K_NEXT)) ++n.step;
	if (gIn.pressed & (1u << K_PREV)) --n.step;
	if (gIn.pressed & (1u << K_CENTRE)) n.select = true;
	if (gIn.released & (1u << K_RETURN)) n.back = true;
	if (gIn.released & (1u << K_PLAY)) n.select = true;
	// Controller: D-pad / stick with repeat (up and left step back, down and right forward,
	// for lists and Cover Flow alike), A select, B back, X switches the game list's view.
	const unsigned kBack = PAD_UP | PAD_LEFT, kForward = PAD_DOWN | PAD_RIGHT;
	unsigned dir = gIn.pad & (kBack | kForward);
	if (gIn.ly < -16000 || gIn.lx < -16000) dir |= PAD_UP;
	if (gIn.ly > 16000 || gIn.lx > 16000) dir |= PAD_DOWN;
	unsigned dir_pressed = gIn.pad_pressed & (kBack | kForward);
	if (dir_pressed) { gNavRepeatAt = now + 380; n.step += (dir_pressed & kForward) ? 1 : -1; }
	else if (dir && now >= gNavRepeatAt) { gNavRepeatAt = now + 90; n.step += (dir & kForward) ? 1 : -1; }
	if (gIn.pad_pressed & PAD_X) n.x = true;
	if (gIn.pad_pressed & (PAD_A | PAD_MENU)) n.select = true;
	if (gIn.pad_pressed & (PAD_B | PAD_VIEW)) n.back = true;
	if (gIn.tap) { n.tap = true; n.tap_x = gIn.tap_x; n.tap_y = gIn.tap_y; }
	gIn.pressed = gIn.released = 0;
	gIn.pad_pressed = 0;
	gIn.tap = false;
	gIn.touch_began = false;
	return n;
}

void ClearInput()
{
	gIn.pressed = gIn.released = 0;
	gIn.pad_pressed = 0;
	gIn.wheel = 0;
	gIn.wheel_acc = 0;
	gIn.tap = gIn.touch_began = false;
}

// ---- touch controls (no controller) -------------------------------------------------
// The game picture sits at the top; the strip below holds C buttons, L, R, Start and
// the player's menu. The firmware reports one touch point at a time, so a touch that
// lands on the picture is an analogue stick centred where it landed.
struct TouchButton { int x, y, w, h; u16 n64; const char *label; bool round; };
enum { TB_MENU = 0xffff };
const TouchButton kTouchButtons[] = {
	// C buttons, in from the bottom-right corner's curve
	{291, 236, 26, 24, U_CBUTTONS, "", true},
	{291, 284, 26, 24, D_CBUTTONS, "", true},
	{265, 260, 26, 24, L_CBUTTONS, "", true},
	{317, 260, 26, 24, R_CBUTTONS, "", true},
	{118, 248, 56, 26, L_TRIG, "L", false},
	{180, 248, 56, 26, R_TRIG, "R", false},
	{118, 284, 56, 26, Z_TRIG, "Z", false},
	{180, 284, 56, 26, START_BUTTON, "START", false},
	{40, 282, 56, 26, TB_MENU, "MENU", false},   // in from the bottom-left corner's curve
};
const int kStickRadius = 44;

bool InGameArea(int x, int y, int gx, int gy) { return x >= gx && x < gx + kGameW && y >= gy && y < gy + kGameH; }

int HitTouchButton(int x, int y)
{
	for (int i = 0; i < (int)(sizeof kTouchButtons / sizeof kTouchButtons[0]); ++i)
	{
		const TouchButton &b = kTouchButtons[i];
		if (x >= b.x - 6 && x < b.x + b.w + 6 && y >= b.y - 4 && y < b.y + b.h + 4) return i;
	}
	return -1;
}

bool UseTouchLayout() { return !PadPresent(); }

bool HitsTouchMenu(int x, int y)
{
	const int hit = UseTouchLayout() ? HitTouchButton(x, y) : -1;
	return hit >= 0 && kTouchButtons[hit].n64 == TB_MENU;
}

void GamePicturePos(int *gx, int *gy)
{
	*gx = (kW - kGameW) / 2;
	*gy = UseTouchLayout() ? 0 : (kH - kGameH) / 2;
}

// ---- N64 pad ---------------------------------------------------------------------
s8 StickAxis(int v, int dead = 7000)
{
	int a = std::abs(v);
	if (a < dead) return 0;
	float f = (float)(a - dead) / (32767.f - dead);
	int out = (int)(f * 80.f + 0.5f);
	out = std::min(out, 80);
	return (s8)(v < 0 ? -out : out);
}

void BuildN64Pad(u16 *buttons, s8 *sx, s8 *sy)
{
	u16 b = 0;
	int x = 0, y = 0;
	const uint64_t now = NowMs();

	// The Q2's own buttons.
	if (gIn.key[K_CENTRE]) b |= A_BUTTON;
	if (gIn.key[K_PLAY]) b |= B_BUTTON;
	if (gIn.key[K_PREV]) b |= Z_TRIG;
	if (gIn.key[K_NEXT]) b |= R_TRIG;
	if (gIn.key[K_RETURN]) b |= START_BUTTON;

	// The wheel (positive is anticlockwise, which is left): C-left/C-right pulses, or steering.
	if (gIn.wheel)
	{
		if (gSettings.wheel == 0)
		{
			gIn.wheel_dir = gIn.wheel > 0 ? 1 : -1;
			gIn.wheel_until = now + 110 + std::min(std::abs(gIn.wheel) * 3, 120);
		}
		else
		{
			gIn.wheel_stick = std::clamp(gIn.wheel_stick - gIn.wheel * 2.5f, -80.f, 80.f);
		}
		gIn.wheel = 0;
	}
	if (gSettings.wheel == 0)
	{
		if (gIn.wheel_dir && now < gIn.wheel_until) b |= gIn.wheel_dir > 0 ? L_CBUTTONS : R_CBUTTONS;
		else gIn.wheel_dir = 0;
	}
	else
	{
		x += (int)gIn.wheel_stick;
		gIn.wheel_stick *= 0.86f;   // eases back to centre
	}

	// Touch: one point, so either a stick or a button.
	if (gIn.touching && UseTouchLayout())
	{
		int gx, gy;
		GamePicturePos(&gx, &gy);
		int hit = HitTouchButton(gIn.tx0, gIn.ty0);
		if (hit >= 0)
		{
			if (kTouchButtons[hit].n64 != TB_MENU) b |= kTouchButtons[hit].n64;
		}
		else if (InGameArea(gIn.tx0, gIn.ty0, gx, gy) || gIn.ty0 >= kGameH)
		{
			float dx = (float)(gIn.tx - gIn.tx0), dy = (float)(gIn.ty - gIn.ty0);
			float len = sqrtf(dx * dx + dy * dy);
			if (len > kStickRadius) { dx *= kStickRadius / len; dy *= kStickRadius / len; }
			x += (int)(dx * 80.f / kStickRadius);
			y += (int)(-dy * 80.f / kStickRadius);
		}
	}
	gIn.touch_began = false;

	// A Q2 Devices controller: Xbox layout to N64.
	if (gIn.pad_seen_ms)
	{
		const unsigned p = gIn.pad;
		if (p & PAD_A) b |= A_BUTTON;
		if (p & (PAD_B | PAD_X)) b |= B_BUTTON;
		if (p & PAD_Y) b |= Z_TRIG;
		if (p & PAD_LB) b |= L_TRIG;
		if (p & PAD_RB) b |= R_TRIG;
		if (p & PAD_MENU) b |= START_BUTTON;
		if (p & PAD_UP) b |= U_JPAD;
		if (p & PAD_DOWN) b |= D_JPAD;
		if (p & PAD_LEFT) b |= L_JPAD;
		if (p & PAD_RIGHT) b |= R_JPAD;
		if (gIn.lt > 400) b |= Z_TRIG;
		if (gIn.rt > 400) b |= R_TRIG;
		if (gIn.rx < -16000) b |= L_CBUTTONS;
		if (gIn.rx > 16000) b |= R_CBUTTONS;
		if (gIn.ry < -16000) b |= U_CBUTTONS;
		if (gIn.ry > 16000) b |= D_CBUTTONS;
		x += StickAxis(gIn.lx);
		y -= StickAxis(gIn.ly);   // Devices' y rises down, the N64's rises up
		if (gIn.pad_pressed & PAD_VIEW) gMenuRequested = true;
		gIn.pad_pressed = 0;
	}
	*buttons = b;
	*sx = (s8)std::clamp(x, -80, 80);
	*sy = (s8)std::clamp(y, -80, 80);
}

void DrawTouchOverlay(u16 held)
{
	if (!UseTouchLayout()) return;
	FillRect(0, kGameH, kW, kH - kGameH, kBackground);
	for (const TouchButton &b : kTouchButtons)
	{
		bool on = b.n64 != TB_MENU && (held & b.n64);
		if (b.round)
		{
			FillCircle(b.x + b.w / 2, b.y + b.h / 2, b.h / 2 + 1, on ? kCYellow : 0x4a3f14);
			// a small arrow-ish dot to tell the four apart
			int cx = b.x + b.w / 2, cy = b.y + b.h / 2;
			int dx = b.n64 == L_CBUTTONS ? -4 : b.n64 == R_CBUTTONS ? 4 : 0;
			int dy = b.n64 == U_CBUTTONS ? -4 : b.n64 == D_CBUTTONS ? 4 : 0;
			FillCircle(cx + dx, cy + dy, 3, on ? 0x201a05 : kCYellow);
		}
		else
		{
			FillRound(b.x, b.y, b.w, b.h, 8, on ? kOverlayOn : kOverlay);
			TextCentred(b.x + b.w / 2, b.y + (b.h - 17) / 2, b.label, kText);
		}
	}
	// The stick, where the finger landed.
	if (gIn.touching && HitTouchButton(gIn.tx0, gIn.ty0) < 0)
	{
		int dx = gIn.tx - gIn.tx0, dy = gIn.ty - gIn.ty0;
		float len = sqrtf((float)(dx * dx + dy * dy));
		if (len > kStickRadius) { dx = (int)(dx * kStickRadius / len); dy = (int)(dy * kStickRadius / len); }
		FillCircle(gIn.tx0, gIn.ty0, kStickRadius, 0xffffff, 40);
		FillCircle(gIn.tx0 + dx, gIn.ty0 + dy, 16, 0xffffff, 110);
	}
	else
	{
		// A stick at rest, as a hint that the picture is the stick.
		FillCircle(87, 268, 20, 0xffffff, 26);
		FillCircle(87, 268, 8, 0xffffff, 70);
	}
}

// ---- showing the game ------------------------------------------------------------
u16 gLastHeld;
int gLastFrameW = kGameW, gLastFrameH = kGameH;
std::vector<u32> gLastFrame(kGameW * kGameH);

void ComposeGame(const u32 *pixels, int w, int h)
{
	int gx, gy;
	GamePicturePos(&gx, &gy);
	if (gSettings.screen == 1 && !UseTouchLayout())
	{
		// Large: scale to the full width (375 x 281).
		const int dw = kW, dh = h * kW / w, oy = (kH - dh) / 2;
		FillRect(0, 0, kW, oy, 0);
		FillRect(0, oy + dh, kW, kH - oy - dh, 0);
		static int xmap[kW];
		for (int x = 0; x < dw; ++x) xmap[x] = x * w / dw;
		for (int y = 0; y < dh; ++y)
		{
			const u32 *src = pixels + (y * h / dh) * w;
			u32 *dst = gCanvas + (oy + y) * kW;
			for (int x = 0; x < dw; ++x) dst[x] = src[xmap[x]];
		}
		return;
	}
	FillRect(0, 0, kW, kH, 0);
	if (w == kGameW && h == kGameH)
	{
		for (int y = 0; y < std::min(h, kH - gy); ++y)
			memcpy(gCanvas + (gy + y) * kW + gx, pixels + y * w, sizeof(u32) * std::min(w, kW - gx));
		return;
	}
	// Half or three-quarter resolution: nearest pixel, stretched to 320x240.
	for (int y = 0; y < kGameH && gy + y < kH; ++y)
	{
		const u32 *src = pixels + (y * h / kGameH) * w;
		u32 *dst = gCanvas + (gy + y) * kW + gx;
		for (int x = 0; x < kGameW; ++x) dst[x] = src[x * w / kGameW];
	}
}

// ---- menus ----------------------------------------------------------------------------
struct MenuRow { std::string label, value; };

// Draws a list panel; returns the row a tap landed on, or -1.
std::string Fit(const std::string &text, int size, int width);

int DrawList(const char *title, const std::vector<MenuRow> &rows, int selected, int *scroll, int top, int bottom,
             int tap_x, int tap_y, bool tapped)
{
	const int row_h = 34;
	const int title_x = std::max(16, CornerInset(top, top + 22, 8));
	Text(title_x, top, Fit(title, 20, kW - 2 * title_x).c_str(), kText, 20);
	const int list_top = top + 32;
	const int visible = std::max(1, (bottom - list_top) / row_h);
	if (selected < *scroll) *scroll = selected;
	if (selected >= *scroll + visible) *scroll = selected - visible + 1;
	*scroll = std::clamp(*scroll, 0, std::max(0, (int)rows.size() - visible));
	int hit = -1;
	for (int i = 0; i < visible && *scroll + i < (int)rows.size(); ++i)
	{
		const int idx = *scroll + i, y = list_top + i * row_h;
		const bool sel = idx == selected;
		const int x = std::max(8, CornerInset(y, y + row_h - 4));   // clear of the round corners
		if (sel) FillRound(x, y, kW - 2 * x, row_h - 4, 8, kAccent);
		const MenuRow &r = rows[idx];
		const int value_w = r.value.empty() ? 0 : TextWidth(r.value.c_str(), 16) + 12;
		Text(x + 12, y + 7, r.label.c_str(), sel ? kAccentText : kText, 16, kW - x - 12 - value_w);
		if (!r.value.empty()) Text(kW - x - 12 - value_w + 12, y + 7, r.value.c_str(), sel ? kAccentText : kDim);
		if (tapped && tap_y >= y && tap_y < y + row_h && tap_x >= 8 && tap_x < kW - 8) hit = idx;
	}
	if ((int)rows.size() > visible)
	{
		// scroll bar, clear of the corners at its ends
		const int track = visible * row_h - 4;
		const int bar = std::max(16, track * visible / (int)rows.size());
		const int pos = (track - bar) * *scroll / std::max(1, (int)rows.size() - visible);
		FillRound(kW - std::max(5, CornerInset(list_top + pos, list_top + pos + bar, 2)), list_top + pos, 3, bar, 1, kDim);
	}
	return hit;
}

const char *kFrameskipNames[] = {"Off", "Auto", "Auto x2", "1 of 2", "2 of 3"};

// The in-game menu. Returns false when the player quits the game.
bool RunGameMenuLoop()
{
	q2_audio_reset();
	enum { R_RESUME, R_SAVE, R_LOAD, R_SLOT, R_SPEED, R_RES, R_THREADS, R_SCREEN, R_FILTER, R_WHEEL, R_SHOWSPEED, R_CPU, R_QUIT, R_COUNT };
	int selected = 0, scroll = 0;
	std::vector<u32> frozen(gCanvas, gCanvas + kW * kH);
	std::string status;
	ClearInput();
	for (;;)
	{
		if (q2_quitting) return false;
		PumpEvents();
		Nav nav = TakeNav();
		selected = std::clamp(selected + nav.step, 0, R_COUNT - 1);

		std::vector<MenuRow> rows(R_COUNT);
		char slot[16];
		snprintf(slot, sizeof slot, "%d", gSettings.slot + 1);
		rows[R_RESUME] = {"Resume", ""};
		rows[R_SAVE] = {"Save state", ""};
		rows[R_LOAD] = {"Load state", ""};
		rows[R_SLOT] = {"State slot", slot};
		rows[R_SPEED] = {"Frame skip", kFrameskipNames[gSettings.frameskip]};
		static const char *const kResNames[] = {"Full", "Half", "3/4"};
		const bool res_now = gQ2Width == ResolutionWidth();
		rows[R_RES] = {"Resolution", std::string(kResNames[gSettings.resolution]) + (res_now ? "" : " (next game)")};
		static const char *const kDrawing[] = {"Same core", "Second core", "Both cores"};
		rows[R_THREADS] = {"Drawing", kDrawing[gSettings.threads]};
		rows[R_SCREEN] = {"Screen", gSettings.screen ? "Large" : "Original"};
		rows[R_FILTER] = {"Texture filter", gSettings.filter ? "Smooth" : "Sharp"};
		rows[R_WHEEL] = {"Wheel", gSettings.wheel ? "Steers stick" : "C-left / C-right"};
		rows[R_SHOWSPEED] = {"Show speed", gSettings.show_speed ? "On" : "Off"};
		rows[R_CPU] = {"CPU", std::string(gSettings.cpu ? "Interpreter" : "Dynarec") +
		                          ((gSettings.cpu == 1) == !gDynarecEnabled ? "" : " (next game)")};
		rows[R_QUIT] = {"Quit game", ""};

		memcpy(gCanvas, frozen.data(), frozen.size() * sizeof(u32));
		FillRect(0, 0, kW, kH, kBackground, 225);
		int hit = DrawList(g_ROM.settings.GameName.empty() ? "N64" : g_ROM.settings.GameName.c_str(), rows, selected,
		                   &scroll, 8, kH - 26, nav.tap_x, nav.tap_y, nav.tap);
		if (!status.empty()) TextCentred(kW / 2, kH - 22, status.c_str(), kDim);
		q2_present();

		if (hit >= 0) { selected = hit; nav.select = true; }
		if (nav.back || gMenuClose) { ClearInput(); return true; }
		if (!nav.select) { q2_wait(q2_clock_ns() + 33000000ull); continue; }
		const fs::path state = gStateDir / (g_ROM.mFileName.stem().string() + ".ss" + std::to_string(gSettings.slot));
		switch (selected)
		{
		case R_RESUME: ClearInput(); return true;
		case R_SAVE:
			CPU_RequestSaveState(state);
			ClearInput();
			return true;
		case R_LOAD:
			if (fs::exists(state)) { CPU_RequestLoadState(state); ClearInput(); return true; }
			status = "No state in this slot";
			break;
		case R_SLOT: gSettings.slot = (gSettings.slot + 1) % 10; break;
		case R_SPEED: gSettings.frameskip = (gSettings.frameskip + 1) % 5; ApplySettings(); break;
		case R_RES: gSettings.resolution = gSettings.resolution == 0 ? 2 : gSettings.resolution == 2 ? 1 : 0; break;   // Full, 3/4, Half
		case R_THREADS: gSettings.threads = (gSettings.threads + 1) % 3; ApplySettings(); break;
		case R_SCREEN: gSettings.screen ^= 1; break;
		case R_FILTER: gSettings.filter ^= 1; ApplySettings(); break;
		case R_WHEEL: gSettings.wheel ^= 1; break;
		case R_SHOWSPEED: gSettings.show_speed ^= 1; break;
		case R_CPU: gSettings.cpu ^= 1; break;
		case R_QUIT: return false;
		}
		SaveSettings();
	}
}

// ---- ROM list ----------------------------------------------------------------------
struct Rom { fs::path path; std::string name; };

std::vector<Rom> ScanRoms()
{
	std::vector<Rom> roms;
	std::error_code ec;
	const std::vector<fs::path> dirs = gRomDir == "/mnt/mmc/ROMs/n64"
		? std::vector<fs::path>{gRomDir}
		: std::vector<fs::path>{gRomDir, gDataDir.parent_path() / "n64", gAppDir / "Roms", gAppDir / "ROMs"};
	for (const fs::path &dir : dirs)
	{
		for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
		{
			if (!it->is_regular_file(ec)) continue;
			std::string ext = it->path().extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
			if (ext != ".z64" && ext != ".n64" && ext != ".v64") continue;
			if (it->path().filename().string()[0] == '.') continue;
			roms.push_back({it->path(), it->path().stem().string()});
		}
		ec.clear();
	}
	std::sort(roms.begin(), roms.end(), [](const Rom &a, const Rom &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
	return roms;
}

// Returns the ROM to play, or an empty path to leave the app.
// A name cut to fit width pixels, with "..." when it doesn't.
std::string Fit(const std::string &text, int size, int width)
{
	if (TextWidth(text.c_str(), size) <= width) return text;
	std::string t = text;
	while (!t.empty() && TextWidth((t + "...").c_str(), size) > width) t.pop_back();
	while (!t.empty() && t.back() == ' ') t.pop_back();
	return t + "...";
}

// The game list: Cover Flow (as Pocket Boy and Q2 Pod's own) or a plain list (Settings: view).
// Cover Flow: the wheel, Previous/Next, a swipe or a controller's D-pad and stick move through
// the games; Centre, Play/Pause, A or a tap on the middle cover starts one; a tap on a side cover
// goes to it. The List / Covers button at the top right (or a controller's X) switches views.
fs::path RunRomList()
{
	std::vector<Rom> roms = ScanRoms();
	printf("[q2-n64] %zu ROM%s in %s\n", roms.size(), roms.size() == 1 ? "" : "s", gRomDir.c_str());
	int selected = 0, scroll = 0;
	for (size_t i = 0; i < roms.size(); ++i)
		if (roms[i].path.filename().string() == gSettings.last_rom) selected = (int)i;
	const std::string covers = (gDataDir / "Covers").string();
	float pos = (float)selected, anim_from = pos, drag_origin = pos;
	uint64_t anim_start = 0;
	bool dragging = false, was_touching = false;
	int prefetched = 0;
	constexpr uint64_t kFlowNs = 170000000ull;
	// The List / Covers button and the title, in from the top corners' curves.
	const int kToggleW = 66, kToggleH = 28, kToggleY = 8;
	const int kToggleX = kW - CornerInset(kToggleY, kToggleY + kToggleH) - kToggleW;
	ClearInput();
	q2_audio_reset();
	auto go_to = [&](int index) {
		index = std::clamp(index, 0, (int)roms.size() - 1);
		if (index == selected && !dragging) return;
		anim_from = pos;
		anim_start = q2_clock_ns();
		selected = index;
		prefetched = 0;
	};
	for (;;)
	{
		if (q2_quitting) return {};
		PumpEvents();
		// Touch: a horizontal drag moves the covers with the finger.
		if (gSettings.view == 0 && !roms.empty())
		{
			if (gIn.touching && !was_touching) { drag_origin = pos; dragging = false; anim_start = 0; }
			if (gIn.touching && (dragging || std::abs(gIn.tx - gIn.tx0) > 10) && gIn.ty0 > 40)
			{
				dragging = true;
				pos = std::clamp(drag_origin - (float)(gIn.tx - gIn.tx0) / COVER_DRAG_PIXELS, -0.4f,
				                 (float)roms.size() - 0.6f);
			}
		}
		was_touching = gIn.touching;
		Nav nav = TakeNav();
		const bool toggle_hit = nav.tap && nav.tap_x >= kToggleX && nav.tap_x < kToggleX + kToggleW &&
		                        nav.tap_y >= kToggleY && nav.tap_y < kToggleY + kToggleH;
		if (toggle_hit || nav.x)
		{
			gSettings.view ^= 1;
			SaveSettings();
			pos = anim_from = (float)selected;
			anim_start = 0;
			nav.tap = false;
		}

		FillRect(0, 0, kW, kH, kBackground);
		if (roms.empty())
		{
			Text(CornerInset(8, 30, 6), 8, "N64", kText, 20);
			TextCentred(kW / 2, 120, "No games yet", kText, 20);
			TextCentred(kW / 2, 156, "Copy .z64, .n64 or .v64 ROMs to", kDim);
			TextCentred(kW / 2, 176, "ROMs/n64 on the card.", kDim);
			q2_present();
			if (nav.back) return {};
			q2_wait(q2_clock_ns() + 250000000ull);
			if (nav.select || nav.tap) roms = ScanRoms();
			continue;
		}

		const char *toggle_label = gSettings.view == 0 ? "List" : "Covers";
		bool launch = false;
		uint64_t next = q2_clock_ns() + 250000000ull;
		if (gSettings.view == 1)
		{
			if (nav.step) selected = std::clamp(selected + nav.step, 0, (int)roms.size() - 1);
			std::vector<MenuRow> rows;
			rows.reserve(roms.size());
			for (const Rom &r : roms) rows.push_back({r.name, ""});
			int hit = DrawList("N64", rows, selected, &scroll, 8, kH - 22, nav.tap ? nav.tap_x : -1, nav.tap_y, nav.tap);
			TextCentred(kW / 2, kH - 20, PadPresent() ? "Controller connected" : "Centre plays  -  hold Return to leave", kDim);
			if (hit >= 0) { selected = hit; launch = true; }
			pos = anim_from = (float)selected;
			next = q2_clock_ns() + 33000000ull;
		}
		else
		{
			if (nav.step) go_to(selected + nav.step);
			// A touch that travelled is a swipe, however its samples arrived.
			const int swipe_dx = nav.tap ? nav.tap_x - gIn.tx0 : 0;
			if (nav.tap && !dragging && std::abs(swipe_dx) > 10 && gIn.ty0 > 40)
			{
				dragging = true;
				pos = std::clamp(drag_origin - (float)swipe_dx / COVER_DRAG_PIXELS, -0.4f, (float)roms.size() - 0.6f);
			}
			// A tap: on the middle cover starts the game, on another goes to it.
			if (nav.tap && !dragging)
			{
				int best = -1;
				float best_d = 1e9f;
				for (int i = std::max(0, selected - 4); i <= std::min((int)roms.size() - 1, selected + 4); ++i)
				{
					const float d = std::abs(i - pos);
					if (d < best_d && cover_hit(roms[i].path.parent_path().c_str(), covers.c_str(),
					                            roms[i].path.filename().c_str(), i - pos, nav.tap_x, nav.tap_y))
					{
						best = i;
						best_d = d;
					}
				}
				if (best == selected && std::abs(pos - selected) < 0.2f) launch = true;
				else if (best >= 0) go_to(best);
			}
			if (nav.tap && dragging)
			{
				// The swipe's end: settle on the nearest cover, a flick going one further.
				dragging = false;
				go_to((int)std::lround(pos));
			}
			if (!gIn.touching && dragging) dragging = false;

			// Ease towards the selection (Pocket Boy's 170 ms cubic).
			const uint64_t now = q2_clock_ns();
			if (anim_start && !dragging)
			{
				const uint64_t elapsed = now - anim_start;
				if (elapsed >= kFlowNs) { pos = (float)selected; anim_start = 0; }
				else
				{
					const float r = 1.0f - (float)elapsed / kFlowNs;
					pos = selected + (anim_from - selected) * r * r * r;
				}
			}
			// Farther covers first, so the middle one overlaps its neighbours.
			const int mid = std::clamp((int)std::lround(pos), 0, (int)roms.size() - 1);
			int left = std::max(0, mid - 4), right = std::min((int)roms.size() - 1, mid + 4);
			uint32_t *canvas = q2_canvas();
			while (left <= right)
			{
				const int i = pos - left > right - pos ? left++ : right--;
				cover_draw(canvas, roms[i].path.parent_path().c_str(), covers.c_str(), roms[i].path.filename().c_str(),
				           i - pos, 0);
			}
			TextCentred(kW / 2, 254, Fit(roms[mid].name, 20, kW - 24).c_str(), kText, 20);
			char count[32];
			snprintf(count, sizeof count, "%d of %zu", mid + 1, roms.size());
			TextCentred(kW / 2, 284, count, kDim);
			Text(CornerInset(8, 30, 6), 8, "N64", kText, 20);
			if (anim_start || dragging) next = now + 16000000ull;
			else if (prefetched < 8)
			{
				// While idle, read the covers around the selection ahead of time.
				const int i = selected + ((prefetched & 1) ? -(prefetched / 2 + 1) : prefetched / 2 + 1);
				if (i >= 0 && i < (int)roms.size())
					cover_prefetch(roms[i].path.parent_path().c_str(), covers.c_str(), roms[i].path.filename().c_str());
				++prefetched;
				next = now + 1000000ull;
			}
		}
		FillRound(kToggleX, kToggleY, kToggleW, kToggleH, 8, kPanel);
		TextCentred(kToggleX + kToggleW / 2, kToggleY + 6, toggle_label, kText);
		q2_present();

		if (nav.back) return {};
		if (nav.select || launch)
		{
			gSettings.last_rom = roms[selected].path.filename().string();
			SaveSettings();
			return roms[selected].path;
		}
		q2_wait(next);
	}
}

void ShowMessage(const char *title, const char *line)
{
	FillRect(0, 0, kW, kH, kBackground);
	TextCentred(kW / 2, 120, title, kText, 20);
	if (line) TextCentred(kW / 2, 156, line, kDim);
	q2_present();
}

bool gQuitGame;
unsigned Q2_FragmentCount()
{
#ifdef DAEDALUS_ENABLE_DYNAREC
	return gFragmentCache.GetCacheSize();
#else
	return 0;
#endif
}
unsigned gFramesShown;

// Watches for Q2 Pod's TERM even while a game shows no frames (loading, a hung ROM),
// and with Q2N64_DEBUG set reports where the CPU is once a second.
void *MonitorThread(void *)
{
	const bool debug = getenv("Q2N64_DEBUG") != nullptr;
	uint64_t quit_at = 0;
	for (;;)
	{
		usleep(250000);
		if (q2_quitting)
		{
			if (!quit_at) quit_at = NowMs();
			if (gGameRunning && !gQuitGame) { gQuitGame = true; CPU_Halt("TERM"); }
			if (NowMs() - quit_at > 2500) { Save_Flush(); _exit(0); }
		}
		// While a game runs, the log gets a heartbeat: every 5 s for the first minute, then every
		// 30 s, so a black screen on a Q2 shows whether the game runs, draws or is stuck.
		static unsigned ticks, game_ticks;
		static unsigned last_vis, last_frames;
		++ticks;
		if (gGameRunning)
		{
			++game_ticks;
			if ((game_ticks <= 240 && game_ticks % 20 == 0) || game_ticks % 120 == 0)
			{
				printf("[q2-n64] %us: VIs %u (+%u) frames %u (+%u) pc %08x dynarec %d fragments %u\n", game_ticks / 4,
				       gQ2VerticalBlanks, gQ2VerticalBlanks - last_vis, gFramesShown, gFramesShown - last_frames,
				       gCPUState.CurrentPC, (int)gDynarecEnabled, Q2_FragmentCount());
				char stats[160];
				q2_present_stats(stats, sizeof stats);
				printf("[q2-n64]   screen: %s\n", stats);
				unsigned underruns, dropped;
				q2_audio_stats(&underruns, &dropped);
				printf("[q2-n64]   sound: ran dry %u times, %u frames dropped, %u queued\n", underruns, dropped, q2_audio_queued());
				fflush(stdout);
				last_vis = gQ2VerticalBlanks;
				last_frames = gFramesShown;
			}
		}
		else
			game_ticks = last_vis = last_frames = 0;
		if (debug && (ticks & 3) == 0)
			fprintf(stderr, "[q2-n64] pc %08x frames %u running %d dynarec %d fragments %u\n", gCPUState.CurrentPC,
			        gFramesShown, (int)gGameRunning, (int)gDynarecEnabled, Q2_FragmentCount());
	}
	return nullptr;
}

fs::path ExeDir()
{
	char buf[4096];
	ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
	if (n <= 0) return fs::current_path();
	buf[n] = 0;
	return fs::path(buf).parent_path();
}

// Daedalus reads its ROM database (roms.ini) and writes saves under its base
// directory, which on the Q2 is the data folder: copy the shipped files there.
void InstallDataFiles()
{
	std::error_code ec;
	for (const char *name : {"roms.ini"})
	{
		fs::path src = gAppDir / name, dst = gDataDir / name;
		if (!fs::exists(src, ec)) continue;
		if (fs::exists(dst, ec) && fs::file_size(dst, ec) == fs::file_size(src, ec) &&
		    fs::last_write_time(dst, ec) >= fs::last_write_time(src, ec))
			continue;
		fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
	}
}
} // namespace

// ---- Daedalus hooks ------------------------------------------------------------------
extern unsigned gQ2VerticalBlanks;

void Q2_ShowFrame(const u32 *pixels, int w, int h)
{
	gCanvas = q2_canvas();
	++gFramesShown;
	gLastFrameW = w;
	gLastFrameH = h;
	ComposeGame(pixels, w, h);
	DrawTouchOverlay(gLastHeld);

	// Once a second: frames drawn, and VI interrupts as a share of the N64's 60 (or 50).
	static uint64_t since;
	static unsigned frames_at, vis_at;
	static char speed[48];
	const uint64_t now = NowMs();
	if (!since) { since = now; frames_at = gFramesShown; vis_at = gQ2VerticalBlanks; }
	if (now - since >= 1000)
	{
		const double secs = (now - since) / 1000.0;
		const double fps = (gFramesShown - frames_at) / secs, vis = (gQ2VerticalBlanks - vis_at) / secs;
		const double full = g_ROM.TvType == OS_TV_PAL ? 50.0 : 60.0;
		snprintf(speed, sizeof speed, "%.0f fps  %.0f%%", fps, 100.0 * vis / full);
		if (getenv("Q2N64_DEBUG")) fprintf(stderr, "[q2-n64] %s\n", speed);
		since = now; frames_at = gFramesShown; vis_at = gQ2VerticalBlanks;
	}
	if (gSettings.show_speed && speed[0])
	{
		const int tw = TextWidth(speed, 16);
		const int right = kW - CornerInset(6, 26, 4);   // in from the top-right corner's curve
		FillRound(right - tw - 12, 6, tw + 12, 20, 6, 0x000000, 150);
		Text(right - tw - 6, 7, speed, kText);
	}
	q2_present();
}

// The in-game menu: true to resume, false to quit the game.
bool RunGameMenu()
{
	gInMenu = true;
	gMenuClose = false;
	const bool resume = RunGameMenuLoop();
	gInMenu = false;
	gMenuClose = gMenuRequested = false;   // a MENU press while it was open doesn't open it again
	return resume;
}

void Q2_EndOfFrame(bool)
{
	PumpEvents();
	if (q2_quitting && !gQuitGame)
	{
		gQuitGame = true;
		CPU_Halt("Q2 Pod closed the game");
		return;
	}
	if (gMenuRequested)
	{
		gMenuRequested = false;
		gCanvas = q2_canvas();
		if (!RunGameMenu())
		{
			gQuitGame = true;
			CPU_Halt("Quit from the menu");
		}
	}
}

void Q2_GetN64Pad(u16 *buttons, s8 *stick_x, s8 *stick_y)
{
	PumpEvents();
	BuildN64Pad(buttons, stick_x, stick_y);
	gLastHeld = *buttons;
	if (*buttons || *stick_x || *stick_y) q2_touch_activity();
}

// Daedalus' debug and console output, unused on the Q2.
void HandleEndOfFrame() {}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	gAppDir = ExeDir();
	const char *overrideData = getenv("Q2N64_DATA");
	const bool onCard = gAppDir.string().rfind("/mnt/mmc/", 0) == 0;
	if (onCard) gDataDir = "/mnt/mmc/q2-n64";
	else if (overrideData && *overrideData) gDataDir = overrideData;
	else
	{
		// Installed as <card>/.n64/q2-n64: data lives in <card>/q2-n64.
		fs::path card = gAppDir.filename().string().rfind(".", 0) == 0 ? gAppDir.parent_path() : gAppDir;
		gDataDir = card / "q2-n64";
	}
	// Everything the player prints goes to q2-n64/q2-n64.log on the card (the last run's
	// is kept as q2-n64-previous.log): Q2 Pod shows nothing when a card game fails.
	{
		std::error_code lec;
		fs::create_directories(gDataDir, lec);
		if (!getenv("Q2N64_HEADLESS") && !getenv("Q2N64_NOLOG"))
		{
			const fs::path log = gDataDir / "q2-n64.log";
			fs::rename(log, gDataDir / "q2-n64-previous.log", lec);
			if (FILE *f = fopen(log.c_str(), "w"))
			{
				fflush(stdout);
				fflush(stderr);
				dup2(fileno(f), 1);
				dup2(fileno(f), 2);
				fclose(f);
				setvbuf(stderr, nullptr, _IONBF, 0);
			}
		}
		time_t now = time(nullptr);
		char when[32];
		strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", localtime(&now));
		printf("[q2-n64] %s, version %s, uid %d, exe %s\n", when, Q2N64_VERSION, (int)getuid(), gAppDir.c_str());
		for (int i = 1; i < argc; ++i) printf("[q2-n64] arg %d: %s\n", i, argv[i]);
	}
	gRomDir = onCard ? fs::path("/mnt/mmc/ROMs/n64") : gDataDir / "ROMs";
	gStateDir = gDataDir / "SaveStates";
	std::error_code ec;
	fs::create_directories(gRomDir, ec);
	fs::create_directories(gStateDir, ec);
	fs::create_directories(gDataDir / "SaveGames", ec);
	fs::create_directories(gDataDir / "Languages", ec);   // Daedalus' Translate_Init lists it
	InstallDataFiles();
	fs::create_directories(gDataDir / "Covers", ec);
	if (onCard) ImportDeviceData(overrideData ? fs::path(overrideData) : fs::path());
	cover_cache_open(gDataDir.c_str());
	if (chdir(gDataDir.c_str()) != 0) perror("chdir");

	// Q2 Pod passes the ALSA device and volume (q2app audio=1).
	const char *device = argc > 1 && argv[1][0] != '-' ? argv[1] : nullptr;
	const char *volume = argc > 2 && argv[2][0] != '-' ? argv[2] : nullptr;
	const char *direct_rom = nullptr;
	for (int i = 1; i + 1 < argc; ++i)
		if (!strcmp(argv[i], "--rom")) direct_rom = argv[i + 1];

	if (!q2_platform_open("n64", device, volume))
	{
		printf("[q2-n64] the Q2's screen or input couldn't be opened\n");
		return 1;
	}
	printf("[q2-n64] screen open\n");
	pthread_t monitor;
	pthread_create(&monitor, nullptr, MonitorThread, nullptr);
	gCanvas = q2_canvas();
	LoadSettings();
	// The owner's boot intro, if there is one (tools/make-intro.py): q2-n64/intro.q2v on
	// the card, else one packed with the player (intro/intro.q2v in the source tree).
	if (!getenv("Q2N64_NOINTRO"))
		for (const fs::path &intro : {gDataDir / "intro.q2v", gAppDir / "intro.q2v"})
			if (fs::exists(intro))
			{
				q2_audio_open();
				printf("[q2-n64] intro %s: %s\n", intro.c_str(), Q2_PlayIntro(intro.c_str()) ? "played" : "not a Q2V1 intro");
				char stats[160];
				q2_present_stats(stats, sizeof stats);
				printf("[q2-n64]   screen: %s\n", stats);
				break;
			}
	ShowMessage("N64", "Starting...");

	printf("[q2-n64] starting the emulator\n");
	if (!System_Init())
	{
		printf("[q2-n64] System_Init failed\n");
		ShowMessage("N64 could not start", "System_Init failed");
		sleep(3);
		q2_platform_close();
		return 1;
	}
	q2_audio_open();
	printf("[q2-n64] ready\n");

	for (;;)
	{
		fs::path rom = direct_rom ? fs::path(direct_rom) : RunRomList();
		if (rom.empty() || q2_quitting) break;
		ShowMessage("Loading", rom.stem().string().c_str());
		printf("[q2-n64] opening %s\n", rom.c_str());
		gQuitGame = false;
		// The renderer takes its screen size when the game opens.
		Q2_AllocateFrameBuffers(ResolutionWidth(), ResolutionWidth() * 3 / 4);
		if (!System_Open(rom))
		{
			ShowMessage("This ROM could not be opened", rom.filename().string().c_str());
			System_Close();
			sleep(2);
			if (direct_rom) break;
			continue;
		}
		ApplySettings();
		gAudioPluginEnabled = APM_ENABLED_SYNC;
		gDynarecEnabled = !(getenv("Q2N64_NODYNAREC") || gSettings.cpu == 1);
		CPU_SelectCore();
		printf("[q2-n64] CPU: %s\n", gDynarecEnabled ? "dynarec" : "interpreter");
		CRomDB::Get()->Commit();
		CPreferences::Get()->Commit();
		gGameRunning = true;
		CPU_Run();
		gGameRunning = false;
		printf("[q2-n64] game ended%s\n", q2_quitting ? " (Q2 Pod asked the player to stop)" : "");
		System_Close();
		q2_audio_reset();
		if (direct_rom || q2_quitting) break;
	}
	Q2_SetThreadedRaster(0);
	System_Finalize();
	q2_platform_close();
	printf("[q2-n64] closed\n");
	return 0;
}
