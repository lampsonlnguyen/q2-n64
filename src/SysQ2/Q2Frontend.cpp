// SPDX-License-Identifier: GPL-2.0-or-later
// The N64 player's front end on the Shanling Q2 (Q2 Pod card app): the ROM list,
// the in-game menu, the Q2's controls and Q2 Devices controllers, and the main loop
// around Daedalus' System_Open / CPU_Run / System_Close.
#include "Base/Types.h"

#include "SysQ2/Q2Frontend.h"
#include "SysQ2/RendererQ2.h"
#include "SysQ2/q2_lang.h"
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
#include <iterator>
#include <zlib.h>

#include "SysQ2/font.h"

extern unsigned gQ2VerticalBlanks;   // GraphicsQ2.cpp: VI interrupts so far

namespace fs = std::filesystem;

extern EFrameskipValue gFrameskipValue;
extern bool gFrameskipActive;

namespace
{
// ---- colours: the N64's own, as Carbon-66's PSX Emu takes the PlayStation's ---------------
// The console's charcoal for the screens, the controller's grey for the title bar, its A button's
// blue for the chosen row, its C buttons' yellow for titles, and its Start red, C yellow, B green
// and A blue for the four stripes at the bars' ends.
const u32 kBackground = 0x1b1c20, kPanel = 0x2c2d33, kText = 0xf0f0f3, kDim = 0x9a9ca6;
const u32 kAccent = 0x1f47b8, kAccentText = 0xffffff, kOverlay = 0x2a2a30, kOverlayOn = 0x1f47b8;
const u32 kN64Bar = 0x8f9096, kN64BarInk = 0x1c1d22, kN64BarLine = 0x5c5d63, kN64Foot = 0x141518;
const u32 kN64Body = 0x2d2e34, kN64BodyLow = 0x17181b, kN64Yellow = 0xf3c300;
const u32 kN64Stripes[4] = {0xe02424, 0xf3c300, 0x129a43, 0x1f47b8};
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
	if (!ImportTree("/mnt/mmc/.emuhub/n64", gRomDir)) ok = false;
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
	int insert = 1;      // 1: the cartridge-insert animation before a game starts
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
		else if (k == "insert") gSettings.insert = std::clamp(n, 0, 1);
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
	    << "\nslot=" << gSettings.slot << "\nwheel=" << gSettings.wheel << "\nresolution=" << gSettings.resolution << "\ndrawing=" << gSettings.threads << "\nspeed=" << gSettings.show_speed << "\nview=" << gSettings.view << "\ncpu=" << gSettings.cpu << "\ninsert=" << gSettings.insert << "\nlast=" << gSettings.last_rom << "\n";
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

// size 16, 20 or 24 (titles). Returns the text width.
// The Q2 Pod language's texts (q2_lang.h). T: an English text of ours, translated; names of games
// and files are never looked up. (Not Daedalus' Translate, which is the core's own.)
inline const char *T(const char *english) { return q2l_text(english); }
struct LangInk { u32 ink; int right; };
void LangPut(void *context, int x, int y, unsigned alpha)
{
	const LangInk &c = *static_cast<const LangInk *>(context);
	if (x < 0 || x >= c.right || x >= kW || y < 0 || y >= kH) return;
	u32 *p = gCanvas + y * kW + x;
	*p = alpha == 255 ? c.ink : Mix(*p, c.ink, alpha);
}

int TextWidth(const char *s, int size)
{
	if (q2l_on()) return q2l_width(s, size);
	const unsigned char *adv = size >= 24 ? advance_24 : size >= 20 ? advance_20 : advance;
	int w = 0;
	for (; *s; ++s) w += adv[GlyphIndex((unsigned char)*s)];
	return w;
}

void Text(int x, int y, const char *s, u32 ink, int size = 16, int right = kW)
{
	if (q2l_on())
	{
		LangInk c = {ink, kW};
		q2l_draw(s, q2l_fit(s, size, right - x), size, x, y, right, LangPut, &c);
		return;
	}
	for (; *s; ++s)
	{
		int g = GlyphIndex((unsigned char)*s);
		int adv = size >= 24 ? advance_24[g] : size >= 20 ? advance_20[g] : advance[g];
		if (x + adv > right) break;
		if (size >= 24) DrawGlyph(x, y, glyphs_24[g], ink, right);
		else if (size >= 20) DrawGlyph(x, y, glyphs_20[g], ink, right);
		else DrawGlyph(x, y, glyphs[g], ink, right);
		x += adv;
	}
}

void TextCentred(int cx, int y, const char *s, u32 ink, int size = 16)
{
	if (q2l_on())
	{
		const int room = 2 * std::min(cx, kW - cx) - 16, own = q2l_fit(s, size, room), w = q2l_width(s, own);
		LangInk c = {ink, kW};
		q2l_draw(s, own, size, cx - std::min(w, room) / 2, y, kW, LangPut, &c);
		return;
	}
	Text(cx - TextWidth(s, size) / 2, y, s, ink, size);
}

// ---- the N64 frame (after PSX Emu's: github.com/Carbon-66/Q2-PSXEmu, src/ui.c) -------------
// A grey title bar (a round button inside the top-left curve, the title, a count, the stripes),
// the charcoal screen, and a dark bar of hints at the foot (a control's mark, then what it does).
const int kBarTop = 46, kBarBot = 286, kBtnX = 54, kBtnY = 28, kBtnR = 13, kHintX = 54;

void Stripes(int y, int h)
{
	for (int i = 0; i < 4; ++i) FillRect(296 + i * 13, y, 13, h, kN64Stripes[i]);
}

// A line w px thick from (x0, y0) to (x1, y1).
void Line(int x0, int y0, int x1, int y1, int w, u32 c)
{
	const int n = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
	for (int i = 0; i <= n; ++i)
		FillRect(x0 + (x1 - x0) * i / std::max(1, n) - w / 2, y0 + (y1 - y0) * i / std::max(1, n) - w / 2, w, w, c);
}

enum { ICON_EXIT, ICON_BACK };
void BarButton(int icon)
{
	FillCircle(kBtnX, kBtnY - 5, kBtnR, kN64BarInk);
	const int cy = kBtnY - 5;
	if (icon == ICON_EXIT)
	{
		Line(kBtnX - 5, cy - 5, kBtnX + 5, cy + 5, 2, kN64Bar);
		Line(kBtnX - 5, cy + 5, kBtnX + 5, cy - 5, 2, kN64Bar);
	}
	else
	{
		Line(kBtnX - 5, cy, kBtnX + 5, cy, 2, kN64Bar);
		Line(kBtnX - 5, cy, kBtnX, cy - 5, 2, kN64Bar);
		Line(kBtnX - 5, cy, kBtnX, cy + 5, 2, kN64Bar);
	}
}

bool HitsBarButton(int x, int y)
{
	const int dx = x - kBtnX, dy = y - (kBtnY - 5);
	return dx * dx + dy * dy <= (kBtnR + 8) * (kBtnR + 8);
}

// The owner's title picture: q2-n64/title.png (or .jpg) on the card, drawn in the title bar in
// place of the app's name, as tall as the bar allows and no wider than the room beside the count.
// The packaged default is installed into the data directory on first launch.
std::vector<u32> gTitlePic;
int gTitleW, gTitleH;

void LoadTitlePicture()
{
	std::vector<fs::path> paths;
	for (const char *name : {"title.png", "title.PNG", "title.jpg", "title.jpeg", "title.JPG"})
		paths.push_back(gDataDir / name);
	paths.push_back(gAppDir / "title.png");
	for (const fs::path &path : paths)
	{
		std::error_code ec;
		if (!fs::is_regular_file(path, ec)) continue;
		std::vector<u32> src(COVER_SIZE * COVER_SIZE);
		unsigned w = 0, h = 0;
		if (!cover_read_image(path.c_str(), src.data(), &w, &h) || !w || !h)
		{
			printf("[q2-n64] title picture %s couldn't be read\n", path.c_str());
			continue;
		}
		// Fit 36 px high and 150 wide, averaging the pixels each one covers (alpha-weighted).
		const float scale = std::min({36.0f / h, 150.0f / w, 1.0f});
		gTitleW = std::max(1, (int)lroundf(w * scale)), gTitleH = std::max(1, (int)lroundf(h * scale));
		gTitlePic.assign(gTitleW * gTitleH, 0);
		for (int y = 0; y < gTitleH; ++y)
			for (int x = 0; x < gTitleW; ++x)
			{
				const int x0 = x * (int)w / gTitleW, x1 = std::max(x0 + 1, (x + 1) * (int)w / gTitleW);
				const int y0 = y * (int)h / gTitleH, y1 = std::max(y0 + 1, (y + 1) * (int)h / gTitleH);
				unsigned r = 0, g = 0, b = 0, a = 0, n = 0;
				for (int sy = y0; sy < y1; ++sy)
					for (int sx = x0; sx < x1; ++sx)
					{
						const u32 c = src[sy * w + sx];
						const unsigned ca = c >> 24;
						r += (c >> 16 & 255) * ca, g += (c >> 8 & 255) * ca, b += (c & 255) * ca, a += ca, ++n;
					}
				gTitlePic[y * gTitleW + x] = a ? (a / n) << 24 | (r / a) << 16 | (g / a) << 8 | (b / a) : 0;
			}
		printf("[q2-n64] title picture %s, %dx%d\n", path.c_str(), gTitleW, gTitleH);
		return;
	}
}

void DrawFrame(const char *title, const char *right, int icon = ICON_EXIT)
{
	for (int y = kBarTop; y < kBarBot; ++y) FillRect(0, y, kW, 1, Mix(kN64Body, kN64BodyLow, (y - kBarTop) * 256 / (kBarBot - kBarTop)));
	FillRect(0, 0, kW, kBarTop, kN64Bar);
	FillRect(0, kBarTop, kW, 2, kN64BarLine);
	Stripes(0, kBarTop);
	BarButton(icon);
	if (!gTitlePic.empty())
	{
		const int ty = (kBarTop - gTitleH) / 2;
		for (int y = 0; y < gTitleH; ++y)
			for (int x = 0; x < gTitleW; ++x)
			{
				const u32 c = gTitlePic[y * gTitleW + x];
				const unsigned a = (c >> 24) + (c >> 31);
				if (a) gCanvas[(ty + y) * kW + 82 + x] = Mix(gCanvas[(ty + y) * kW + 82 + x], c & 0xffffff, a);
			}
	}
	else Text(82, (kBarTop - 17) / 2 - 5 + 1, title, kN64BarInk, 24, 288 - (right ? TextWidth(right, 16) + 8 : 0));
	if (right) Text(288 - TextWidth(right, 16), (kBarTop - 11) / 2 - 3, right, kN64BarInk, 16);
	FillRect(0, kBarBot, kW, kH - kBarBot, kN64Foot);
	Stripes(kBarBot, kH - kBarBot);
}

enum { MARK_CENTRE, MARK_WHEEL, MARK_PLAY, MARK_VIEW };
// One hint in the foot bar at x; returns where the next one goes.
int Hint(int x, int mark, const char *what)
{
	const int y = kBarBot + (kH - kBarBot) / 2 - 3, ink = 0xe6e6ea;
	if (mark == MARK_CENTRE) FillCircle(x + 8, y, 7, ink);
	if (mark == MARK_WHEEL) { FillCircle(x + 8, y, 8, ink); FillCircle(x + 8, y, 5, kN64Foot); }
	if (mark == MARK_PLAY)
		for (int i = 0; i < 14; ++i) FillRect(x + 3 + i, y - 7 + i / 2, 1, 14 - i, ink);
	if (mark == MARK_VIEW)
		for (int i = 0; i < 3; ++i) FillRect(x + 1, y - 6 + i * 5, 15, 3, ink);
	what = T(what);
	if (q2l_on())
	{
		const int room = 56;   // three hints share the foot, left of the stripes
		Text(x + 21, y - 9, what, ink, 16, x + 21 + room);
		return x + 21 + q2l_width(what, q2l_fit(what, 16, room)) + 10;
	}
	Text(x + 21, y - 9, what, ink, 16);
	return x + 21 + TextWidth(what, 16) + 12;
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
	Text(title_x, top, Fit(title, 20, kW - 2 * title_x).c_str(), kN64Yellow, 20);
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
		Text(x + 12, y + 7, T(r.label.c_str()), sel ? kAccentText : kText, 16, kW - x - 12 - value_w);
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

extern bool gCartFlow;
void DressAsCart(const uint32_t *art, unsigned w, unsigned h, bool has_art, const char *name, uint32_t *out,
                 unsigned *ow, unsigned *oh);

const char *kFrameskipNames[] = {"Off", "Auto", "Auto x2", "1 of 2", "2 of 3"};

// The in-game menu. Returns false when the player quits the game.
bool RunGameMenuLoop()
{
	q2_audio_reset();
	enum { R_RESUME, R_SAVE, R_LOAD, R_SLOT, R_SPEED, R_RES, R_THREADS, R_SCREEN, R_FILTER, R_WHEEL, R_SHOWSPEED, R_INSERT, R_CPU, R_QUIT, R_COUNT };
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
		rows[R_SPEED] = {"Frame skip", T(kFrameskipNames[gSettings.frameskip])};
		static const char *const kResNames[] = {"Full", "Half", "3/4"};
		const bool res_now = gQ2Width == ResolutionWidth();
		rows[R_RES] = {"Resolution", std::string(T(kResNames[gSettings.resolution])) + (res_now ? "" : T(" (next game)"))};
		static const char *const kDrawing[] = {"Same core", "Second core", "Both cores"};
		rows[R_THREADS] = {"Drawing", T(kDrawing[gSettings.threads])};
		rows[R_SCREEN] = {"Screen", T(gSettings.screen ? "Large" : "Original")};
		rows[R_FILTER] = {"Texture filter", T(gSettings.filter ? "Smooth" : "Sharp")};
		rows[R_WHEEL] = {"Wheel", T(gSettings.wheel ? "Steers stick" : "C-left / C-right")};
		rows[R_SHOWSPEED] = {"Show speed", T(gSettings.show_speed ? "On" : "Off")};
		rows[R_INSERT] = {"Cartridge insert", T(gSettings.insert ? "On" : "Off")};
		rows[R_CPU] = {"CPU", std::string(gSettings.cpu ? "Interpreter" : "Dynarec") +
		                          ((gSettings.cpu == 1) == !gDynarecEnabled ? "" : T(" (next game)"))};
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
			status = T("No state in this slot");
			break;
		case R_SLOT: gSettings.slot = (gSettings.slot + 1) % 10; break;
		case R_SPEED: gSettings.frameskip = (gSettings.frameskip + 1) % 5; ApplySettings(); break;
		case R_RES: gSettings.resolution = gSettings.resolution == 0 ? 2 : gSettings.resolution == 2 ? 1 : 0; break;   // Full, 3/4, Half
		case R_THREADS: gSettings.threads = (gSettings.threads + 1) % 3; ApplySettings(); break;
		case R_SCREEN: gSettings.screen ^= 1; break;
		case R_FILTER: gSettings.filter ^= 1; ApplySettings(); break;
		case R_WHEEL: gSettings.wheel ^= 1; break;
		case R_SHOWSPEED: gSettings.show_speed ^= 1; break;
		case R_INSERT:
			gSettings.insert ^= 1;
			gCartFlow = gSettings.insert && !getenv("Q2N64_PLAINCOVERS");
			cover_set_dresser(gCartFlow ? DressAsCart : nullptr);
			break;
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
	const std::vector<fs::path> dirs = gRomDir == "/mnt/mmc/.emuhub/ROMs/n64"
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
	int view_x0 = 0, view_x1 = 0;   // the foot bar's List / Covers hint, a tap there switches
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
			if (gIn.touching && (dragging || std::abs(gIn.tx - gIn.tx0) > 10) && gIn.ty0 > kBarTop && gIn.ty0 < kBarBot)
			{
				dragging = true;
				pos = std::clamp(drag_origin - (float)(gIn.tx - gIn.tx0) / COVER_DRAG_PIXELS, -0.4f,
				                 (float)roms.size() - 0.6f);
			}
		}
		was_touching = gIn.touching;
		Nav nav = TakeNav();
		const bool toggle_hit = nav.tap && nav.tap_y >= kBarBot && nav.tap_x >= view_x0 && nav.tap_x < view_x1;
		if (nav.tap && HitsBarButton(nav.tap_x, nav.tap_y)) return {};   // the bar's X leaves
		if (nav.tap && (gIn.ty0 < kBarTop || gIn.ty0 >= kBarBot) && !toggle_hit) nav.tap = false;   // the bars aren't the list
		if (toggle_hit || nav.x)
		{
			gSettings.view ^= 1;
			SaveSettings();
			pos = anim_from = (float)selected;
			anim_start = 0;
			nav.tap = false;
		}

		if (roms.empty())
		{
			DrawFrame("N64", "0 / 0");
			Hint(kHintX, MARK_CENTRE, "Look again");
			Text(40, 74, T("No games yet."), kN64Yellow, 20, kW - 24);
			static const char *const lines[] = {"Copy your own .z64, .n64 or", ".v64 ROMs to ROMs/n64 on the", "card, then press Centre."};
			static const char *const lang_lines[] = {"Copy games to:", ".emuhub/ROMs/n64", "Then press Centre."};
			for (int i = 0; i < 3; ++i) Text(40, 110 + i * 26, q2l_on() ? T(lang_lines[i]) : lines[i], kText, 16, kW - 24);
			q2_present();
			if (nav.back) return {};
			q2_wait(q2_clock_ns() + 250000000ull);
			if (nav.select || nav.tap) roms = ScanRoms();
			continue;
		}

		const char *toggle_label = gSettings.view == 0 ? "List" : "Covers";
		char count[32];
		snprintf(count, sizeof count, "%d / %zu", selected + 1, roms.size());
		DrawFrame("N64", count);
		{
			int x = Hint(kHintX, MARK_CENTRE, "Play");
			x = Hint(x, MARK_WHEEL, "Browse");
			view_x0 = x - 4;
			view_x1 = Hint(x, MARK_VIEW, toggle_label);
		}
		bool launch = false;
		uint64_t next = q2_clock_ns() + 250000000ull;
		if (gSettings.view == 1)
		{
			if (nav.step) selected = std::clamp(selected + nav.step, 0, (int)roms.size() - 1);
			// The plain list, as PSX Emu's: rows on the charcoal, the chosen one in the A button's blue.
			const int row_h = 27, list_y = kBarTop + 8, visible = (kBarBot - 4 - list_y) / row_h;
			if (selected < scroll) scroll = selected;
			if (selected >= scroll + visible) scroll = selected - visible + 1;
			scroll = std::clamp(scroll, 0, std::max(0, (int)roms.size() - visible));
			int hit = -1;
			for (int r = 0; r < visible && scroll + r < (int)roms.size(); ++r)
			{
				const int i = scroll + r, y = list_y + r * row_h;
				if (i == selected) FillRect(14, y, kW - 28, row_h - 2, kAccent);
				Text(24, y + 1, Fit(roms[i].name, 20, kW - 48).c_str(), i == selected ? kAccentText : kText, 20);
				if (nav.tap && nav.tap_y >= y && nav.tap_y < y + row_h) hit = i;
			}
			if (hit >= 0) { if (hit == selected) launch = true; else selected = hit; }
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
			TextCentred(kW / 2, 252, Fit(roms[mid].name, 20, kW - 40).c_str(), kText, 20);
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

// ---- cartridge insert (after slot., slot-cfw.fyi) -----------------------------------
// Before a game starts, its cover turns into an N64 cartridge with the artwork as its label,
// drops into a console's slot with a clunk, and the power light comes on. Any key, a tap or a
// controller button skips to the end; Settings (in-game menu) -> Cartridge insert turns it off.
namespace slot
{
const int kCartW = 160, kCartH = 104;                       // the Game Pak, at 1:1: wider than tall
const int kLabelX = 36, kLabelY = 7, kLabelW = 88, kLabelH = 72;
const int kSlotY = 197;                                     // the top of the console's front, under the cartridge
const int kHoverY = 40, kSeatedY = kSlotY - kLabelY - kLabelH - 5;   // cartridge top: before the drop, and seated
const u32 kInk = 0x2c2931;   // the outlines, as in a flat drawing

inline u32 Alpha(u32 c, unsigned a) { return (c & 0xffffff) | (u32)std::min(a, 255u) << 24; }
inline u32 Blend(u32 under, u32 over, unsigned a) { return a >= 256 ? over : a == 0 ? under : Mix(under, over, a); }

// An image sampled bilinearly at (u, v) in its own pixels; alpha in the top byte.
u32 Sample(const u32 *px, int w, int h, float u, float v)
{
	u = std::clamp(u - 0.5f, 0.0f, (float)w - 1.001f);
	v = std::clamp(v - 0.5f, 0.0f, (float)h - 1.001f);
	const int x = (int)u, y = (int)v;
	const unsigned fx = (unsigned)((u - x) * 256), fy = (unsigned)((v - y) * 256);
	const int x1 = std::min(x + 1, w - 1), y1 = std::min(y + 1, h - 1);
	auto lerp = [](u32 a, u32 b, unsigned f) {
		const u32 ag = (a >> 8) & 0xff00ff, bg = (b >> 8) & 0xff00ff, ar = a & 0xff00ff, br = b & 0xff00ff;
		return ((((ag * (256 - f) + bg * f) >> 8) & 0xff00ff) << 8) | (((ar * (256 - f) + br * f) >> 8) & 0xff00ff);
	};
	return lerp(lerp(px[y * w + x], px[y * w + x1], fx), lerp(px[y1 * w + x], px[y1 * w + x1], fx), fy);
}

// The label: the cover filling it (cropped, not squashed), or for a game without artwork its
// name on a plain label.
void MakeLabelFrom(std::vector<u32> &label, const u32 *px, unsigned w, unsigned h, bool art,
                   const std::string &name, int kLabelW, int kLabelH)
{
	label.assign(kLabelW * kLabelH, 0xff000000u);
	if (art && w && h)
	{
		const float scale = std::max((float)kLabelW / w, (float)kLabelH / h);
		// Cropped towards the top, where box art carries its title, and that part shows above the slot.
		const float ox = (w - kLabelW / scale) * 0.5f, oy = (h - kLabelH / scale) * 0.2f;
		for (int y = 0; y < kLabelH; ++y)
			for (int x = 0; x < kLabelW; ++x)
			{
				const u32 c = Sample(px, (int)w, (int)h, ox + (x + 0.5f) / scale, oy + (y + 0.5f) / scale);
				label[y * kLabelW + x] = 0xff000000u | Blend(0xffffff, c, (c >> 24) + (c >> 31));   // see-through art on white
			}
	}
	else
	{
		// No artwork: a dark label with the game's name, drawn with the list's font.
		std::vector<u32> scratch(kW * kH);
		u32 *saved = gCanvas;
		gCanvas = scratch.data();
		const int band = std::min(26, kLabelH * 3 / 10);   // the name sits high, in what shows above the slot
		for (int y = 0; y < kLabelH; ++y) FillRect(0, y, kLabelW, 1, Mix(0x2f4470, 0x16203a, y * 256 / kLabelH));
		FillRect(0, band, kLabelW, 2, 0xe6b422);
		TextCentred(kLabelW / 2, band / 2 - 8, "N64", 0xe6b422, 16);
		std::string first = Fit(name, 16, kLabelW - 8), second;
		if (first != name)
		{
			// Two lines when it doesn't fit on one: break at the last space that fits.
			size_t cut = first.size() > 3 ? name.rfind(' ', first.size() - 3) : std::string::npos;
			if (cut != std::string::npos && cut > 0)
			{
				first = name.substr(0, cut);
				second = Fit(name.substr(cut + 1), 16, kLabelW - 8);
				first = Fit(first, 16, kLabelW - 8);
			}
		}
		TextCentred(kLabelW / 2, band + 5, first.c_str(), kText, 16);
		if (!second.empty()) TextCentred(kLabelW / 2, band + 23, second.c_str(), kText, 16);
		for (int y = 0; y < kLabelH; ++y) memcpy(&label[y * kLabelW], &scratch[y * kW], kLabelW * sizeof(u32));
		gCanvas = saved;
		for (u32 &p : label) p |= 0xff000000u;
	}
	// A little gloss across the top, as a printed label catches the light.
	for (int y = 0; y < kLabelH * 3 / 10; ++y)
		for (int x = 0; x < kLabelW; ++x)
			label[y * kLabelW + x] = 0xff000000u | Mix(label[y * kLabelW + x], 0xffffff, 22 - y * 22 / (kLabelH * 3 / 10));
}

void MakeLabel(std::vector<u32> &label, const fs::path &rom, int lw = slot::kLabelW, int lh = slot::kLabelH)
{
	const u32 *px;
	unsigned w, h;
	const std::string covers = (gDataDir / "Covers").string();
	const bool art = cover_image(rom.parent_path().c_str(), covers.c_str(), rom.filename().c_str(), &px, &w, &h);
	MakeLabelFrom(label, px, w, h, art, rom.stem().string(), lw, lh);
}

// The cartridge at 1:1, ARGB (0 alpha outside it), drawn flat like the console: a grey Game Pak
// with round shoulders and a dark outline, plain side panels each with a lighter raised strip,
// and the label set in the middle.
void MakeCart(std::vector<u32> &cart, const std::vector<u32> &label)
{
	cart.assign(kCartW * kCartH, 0);
	auto inside = [](int x, int y) {
		if (x < 0 || y < 0 || x >= kCartW || y >= kCartH) return false;
		const int r = 13;   // the shoulders; the foot is hidden in the console
		if (y < r && (x < r || x >= kCartW - r))
		{
			const int dx = x < r ? r - x : x - (kCartW - 1 - r), dy = r - y;
			return dx * dx + dy * dy <= r * r;
		}
		return true;
	};
	for (int y = 0; y < kCartH; ++y)
		for (int x = 0; x < kCartW; ++x)
		{
			if (!inside(x, y)) continue;
			u32 c = 0xb9babe;   // the panels
			if (!inside(x - 3, y) || !inside(x + 3, y) || !inside(x, y - 3)) c = kInk;
			else if ((x >= 9 && x < kLabelX - 7) || (x >= kLabelX + kLabelW + 7 && x < kCartW - 9))
				c = y >= 9 ? 0xd3d4d8 : c;                           // the raised strips
			if (c != kInk && (x == 8 || x == kLabelX - 7 || x == kLabelX + kLabelW + 6 || x == kCartW - 10) && y >= 9)
				c = 0x8c8d92;                                         // their edges
			cart[y * kCartW + x] = 0xff000000u | c;
		}
	for (int y = kLabelY - 2; y < kLabelY + kLabelH + 2; ++y)
		for (int x = kLabelX - 2; x < kLabelX + kLabelW + 2; ++x)
			cart[y * kCartW + x] = 0xff000000u | kInk;
	for (int y = 0; y < kLabelH; ++y)
		memcpy(&cart[(kLabelY + y) * kCartW + kLabelX], &label[y * kLabelW], kLabelW * sizeof(u32));
}

// An image drawn into the canvas at a (possibly scaled) rectangle, faded by alpha (0..256),
// only above clip_y.
void Blit(const u32 *px, int w, int h, float x, float y, float dw, float dh, unsigned alpha, int clip_y = kH)
{
	if (dw < 1 || dh < 1 || !alpha) return;
	const int x0 = std::max(0, (int)floorf(x)), x1 = std::min(kW, (int)ceilf(x + dw));
	const int y0 = std::max(0, (int)floorf(y)), y1 = std::min({kH, clip_y, (int)ceilf(y + dh)});
	const bool exact = std::abs(dw - w) < 0.01f && std::abs(dh - h) < 0.01f;
	for (int yy = y0; yy < y1; ++yy)
	{
		u32 *row = gCanvas + yy * kW;
		const float v = (yy + 0.5f - y) * h / dh;
		if (v < 0 || v >= h) continue;
		for (int xx = x0; xx < x1; ++xx)
		{
			const float u = (xx + 0.5f - x) * w / dw;
			if (u < 0 || u >= w) continue;
			const u32 c = exact ? px[(int)v * w + (int)u] : Sample(px, w, h, u, v);
			const unsigned a = ((c >> 24) + (c >> 31)) * alpha >> 8;
			if (a) row[xx] = Blend(row[xx], c & 0xffffff, a);
		}
	}
}

// The console, after the N64 drawn flat and straight on (outlined, as in a sticker), in two
// layers so the cartridge goes in between: the back (the dark top, rising in a mound behind the
// cartridge) and the front (the purple-grey face, rising in a dome under the cartridge and so
// hiding its foot; the glossy badge, left blank: no logo; four controller ports with their
// player dots; the power light; the barrel legs at the corners; the line it stands on).
// Everything moves down by dy; light (0..256) turns the power light on.
const u32 kFace = 0x5f5866, kTop = 0x403e45;
const int kBodyHalf = 158, kBase = 285;   // half the body's width; the bottom of the ground line

inline float Smooth(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); }
// Outlines, relative to the slot line, at d pixels from the middle.
float TopEdge(float d) { return -16 + 24 * Smooth((d - 58) / 74); }      // the dark top's far edge
float FaceEdge(float d) { return 0 + 19 * Smooth((d - 70) / 42); }      // the front's top: the dome under the cartridge

// The body's outline at x for rows from top to bottom, rounded at its outer ends.
void BodyColumn(int x, int top, int bottom, u32 fill)
{
	if (top >= bottom) return;
	for (int y = std::max(0, top); y < std::min(kH, bottom); ++y) gCanvas[y * kW + x] = y < top + 2 ? kInk : fill;
}

void DrawConsoleBack(int dy)
{
	const int cx = kW / 2, sy = kSlotY + dy;
	FillCircle(cx, sy + 40, 152, 0x24252c, 160);   // a soft pool of light behind it
	for (int x = cx - kBodyHalf; x < cx + kBodyHalf; ++x)
	{
		const float d = std::abs(x + 0.5f - cx);
		int top = sy + (int)lroundf(TopEdge(d));
		if (d > kBodyHalf - 12) top += 12 - (int)lroundf(sqrtf(std::max(0.0f, 144 - (d - kBodyHalf + 12) * (d - kBodyHalf + 12))));   // round ends
		BodyColumn(x, top, sy + 40, kTop);
		if (top + 2 < kH && top + 2 >= 0) gCanvas[(top + 2) * kW + x] = 0x55535b;   // light along its edge
	}
	for (int y = std::max(0, sy + 10); y < std::min(kH, sy + 40); ++y) { gCanvas[y * kW + cx - kBodyHalf] = kInk; gCanvas[y * kW + cx + kBodyHalf - 1] = kInk; }
}

// A controller port: an outlined light ring, and in it a grey half-disc (flat side up) with
// three holes; its player's dots below.
void Port(int cx, int cy, int player)
{
	FillCircle(cx, cy, 16, kInk);
	FillCircle(cx, cy, 14, 0xc9c9ce);
	FillCircle(cx, cy, 11, kInk);
	FillCircle(cx, cy, 10, 0xe9e9ec);
	for (int y = 0; y <= 8; ++y)
	{
		const int hw = (int)lroundf(8.5f * sqrtf(std::max(0.0f, 1 - (y / 8.5f) * (y / 8.5f))));
		FillRect(cx - hw - 1, cy - 4 + y, 2 * hw + 2, 1, kInk);
		if (y < 8) FillRect(cx - hw + 1, cy - 3 + y, std::max(0, 2 * hw - 2), 1, 0x8e8b94);
	}
	for (int i = -1; i <= 1; ++i) FillCircle(cx + i * 4, cy - 1, 1, 0xf2f2f4);
	for (int i = 0; i < player; ++i) FillCircle(cx - (player - 1) * 3 + i * 6, cy + 21, 1, kInk);
}

// A barrel leg: outlined, a little narrower at its foot, an oval top showing its inside, a lit
// band down the left, two rings round it.
void Leg(int cx, int top, int bottom)
{
	const int rim = 32, foot = 27;
	auto half = [&](int y) { return foot + (rim - foot) * (bottom - y) / std::max(1, bottom - top); };
	for (int y = top; y <= bottom + 4; ++y)
	{
		const int yy = std::min(y, bottom);
		int hw = half(yy) + 2;
		if (y > bottom) hw = (int)lroundf((half(bottom) + 2) * sqrtf(std::max(0.0f, 1 - ((y - bottom) / 4.5f) * ((y - bottom) / 4.5f))));
		FillRect(cx - hw, y, 2 * hw, 1, kInk);
	}
	for (int y = top; y <= bottom + 2; ++y)
	{
		const int yy = std::min(y, bottom);
		int hw = half(yy);
		if (y > bottom) hw = (int)lroundf(hw * sqrtf(std::max(0.0f, 1 - ((y - bottom) / 3.0f) * ((y - bottom) / 3.0f))));
		FillRect(cx - hw, y, 2 * hw, 1, kFace);
		FillRect(cx - hw + 6, y, 7, 1, 0x6e6775);
		FillRect(cx + hw - 8, y, 5, 1, 0x534c59);
	}
	// Rings near the foot, curving with it.
	for (int ring : {bottom - 18, bottom - 8})
		for (int x = -half(ring); x < half(ring); ++x)
		{
			const int sag = (int)lroundf(3 * sqrtf(std::max(0.0f, 1 - (float)(x * x) / (half(ring) * half(ring)))));
			FillRect(cx + x, ring + sag, 1, 2, kInk);
		}
	// The oval top: rim, then the inside.
	for (int y = -7; y <= 7; ++y)
	{
		const float t = y / 7.5f;
		const int hw = (int)lroundf((rim + 2) * sqrtf(std::max(0.0f, 1 - t * t)));
		FillRect(cx - hw, top + y, 2 * hw, 1, kInk);
		const int iw = (int)lroundf(rim * sqrtf(std::max(0.0f, 1 - (y / 5.5f) * (y / 5.5f))));
		if (std::abs(y) <= 5) FillRect(cx - iw, top + y, 2 * iw, 1, y < 0 ? 0x7c7583 : 0x6b6472);
	}
}

void DrawConsoleFront(int dy, unsigned light)
{
	const int cx = kW / 2, sy = kSlotY + dy, bottom = kBase - 7 + dy;
	// The line it stands on.
	FillRound(cx - 172, bottom + 2, 344, 5, 2, 0x47475a);
	// The face, column by column: the dome under the cartridge, the halftone, darker at the foot.
	for (int x = cx - kBodyHalf; x < cx + kBodyHalf; ++x)
	{
		const float d = std::abs(x + 0.5f - cx);
		const int top = sy + (int)lroundf(FaceEdge(d));
		for (int y = std::max(0, top); y < std::min(kH, bottom); ++y)
		{
			u32 c = kFace;
			if (y < top + 2 || d > kBodyHalf - 2 || y >= bottom - 2) c = kInk;
			else if (y >= bottom - 12) c = 0x554e5c;                                           // the foot band
			else if (y % 3 == 0 && ((x + (y / 3 & 1) * 2) & 3) == 0) c = 0x524b58;             // halftone
			gCanvas[y * kW + x] = c;
		}
	}
	FillRect(cx - kBodyHalf, bottom - 13, 2 * kBodyHalf, 2, kInk);   // the groove above the foot
	// The badge: a dark glossy window, round at the corners, a little narrower at the bottom.
	const int bt = sy + 6, bh = 38;
	for (int y = 0; y < bh; ++y)
	{
		const int r = 9;
		int hw = 33 - y * 5 / bh;
		const int dy0 = y < r ? r - y : y >= bh - r ? y - (bh - 1 - r) : 0;
		if (dy0) hw -= r - (int)lroundf(sqrtf((float)(r * r - dy0 * dy0)));
		FillRect(cx - hw - 2, bt + y, 2 * hw + 4, 1, kInk);
		if (y >= 2 && y < bh - 2) FillRect(cx - hw, bt + y, 2 * hw, 1, 0x2d2a33);
	}
	for (int y = 5; y < 30; ++y)   // the gloss: a curved highlight down the left
	{
		const int x = cx - 27 + (int)lroundf(4 * sinf((y - 5) / 25.0f * (float)M_PI));
		FillRect(x, bt + y, 3, 1, 0x4d4955);
	}
	// Four ports, two either side of the badge, with their player dots.
	Port(cx - 90, sy + 48, 1);
	Port(cx - 53, sy + 48, 2);
	Port(cx + 53, sy + 48, 3);
	Port(cx + 90, sy + 48, 4);
	// The power light: the oval under the badge.
	if (light)
	{
		FillCircle(cx, sy + 66, 16, 0xff2a1f, light * 26 / 256);
		FillCircle(cx, sy + 66, 8, 0xff3b2f, light * 64 / 256);
	}
	FillRound(cx - 10, sy + 63, 20, 6, 3, kInk);
	FillRound(cx - 8, sy + 64, 16, 4, 2, Mix(0x3a3540, 0xff4a3c, light));
	// The barrel legs at the corners, in front of everything.
	Leg(cx - 146, sy + 33, bottom - 2);
	Leg(cx + 146, sy + 33, bottom - 2);
}

// The clunk of a cartridge going home, made at 22,050 Hz: a falling low thump, the click of the
// edge connector and, a moment later, the slot's flaps closing on it.
std::vector<int16_t> Clunk()
{
	const unsigned rate = 22050, n = rate * 22 / 100;
	std::vector<int16_t> out(n * 2);
	uint32_t noise = 0x1234567u;
	float hp = 0, prev = 0, phase = 0;
	for (unsigned i = 0; i < n; ++i)
	{
		const float t = (float)i / rate;
		phase += 2.0f * (float)M_PI * (150.0f - 80.0f * std::min(1.0f, t / 0.06f)) / rate;
		float s = 0.55f * sinf(phase) * expf(-t / 0.045f);
		noise = noise * 1664525u + 1013904223u;
		const float white = (float)(int32_t)noise / 2147483648.0f;
		hp = 0.6f * (hp + white - prev);   // brighter clicks: high-passed noise
		prev = white;
		s += 0.5f * hp * expf(-t / 0.005f);
		if (t > 0.038f) s += 0.28f * hp * expf(-(t - 0.038f) / 0.004f) + 0.12f * sinf(phase * 1.7f) * expf(-(t - 0.038f) / 0.03f);
		const int16_t v = (int16_t)std::clamp(s * 30000.0f, -32767.0f, 32767.0f);
		out[2 * i] = out[2 * i + 1] = v;
	}
	return out;
}

inline float EaseOut(float t) { t = 1 - t; return 1 - t * t * t; }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
} // namespace slot

// The photographic scene (art/slot.q2s, made by tools/make-slot-scene.py from a render of the
// console): the console cut out (its shadow a darkening), the cartridge with the place for each
// game's label, and where things go. The backdrop is drawn in the Q2 Pod theme's colours. Read once from beside the player, or from
// q2-n64/slot.q2s on the card to try another; without it the console is drawn (slot::Draw*).
struct SlotScene
{
	bool ok = false;
	std::vector<u32> plate, cart;
	int cw = 0, ch = 0, lx = 0, ly = 0, lw = 0, lh = 0;
	int seat_x = 0, seat_y = 0, slot_y = 0, hover_y = 0, led_x = 0, led_y = 0, led_w = 0, led_h = 0;
};

bool gCartFlow;   // Cover Flow shows cartridges (cover_set_dresser(DressAsCart))

const SlotScene &LoadSlotScene()
{
	static SlotScene scene;
	static bool tried;
	if (tried) return scene;
	tried = true;
	for (const fs::path &path : {gDataDir / "slot.q2s", gAppDir / "slot.q2s"})
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) continue;
		std::vector<unsigned char> f((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		size_t at = 0;
		auto u16 = [&]() { unsigned v = at + 2 <= f.size() ? f[at] | f[at + 1] << 8 : 0; at += 2; return v; };
		auto u32v = [&]() { unsigned v = u16(); return v | u16() << 16; };
		auto unpack = [&](std::vector<u32> &out, unsigned w, unsigned h, unsigned channels) {
			const unsigned size = u32v();
			// No sums that can wrap round: size_t is 32 bits on the Q2.
			if (at > f.size() || size > f.size() - at || !w || !h || w > 1024 || h > 1024) return false;
			std::vector<unsigned char> raw((size_t)w * h * channels);
			uLongf len = raw.size();
			if (uncompress(raw.data(), &len, f.data() + at, size) != Z_OK || len != raw.size()) return false;
			at += size;
			out.resize((size_t)w * h);
			for (size_t i = 0; i < out.size(); ++i)
			{
				const unsigned char *p = &raw[i * channels];
				out[i] = (channels == 4 ? (u32)p[3] << 24 : 0xff000000u) | p[0] << 16 | p[1] << 8 | p[2];
			}
			return true;
		};
		if (f.size() < 8 || memcmp(f.data(), "Q2S2", 4)) continue;
		at = 4;
		if (u16() != (unsigned)kW || u16() != (unsigned)kH || !unpack(scene.plate, kW, kH, 4)) continue;
		scene.cw = u16(), scene.ch = u16();
		if (!unpack(scene.cart, scene.cw, scene.ch, 4)) continue;
		scene.lx = u16(), scene.ly = u16(), scene.lw = u16(), scene.lh = u16();
		scene.seat_x = (int16_t)u16(), scene.seat_y = (int16_t)u16(), scene.slot_y = u16(), scene.hover_y = u16();
		scene.led_x = u16(), scene.led_y = u16(), scene.led_w = u16(), scene.led_h = u16();
		u32v();
		if (at > f.size() || !scene.lw || !scene.lh || scene.lw > kW || scene.lh > kH || scene.led_w > kW || scene.led_h > kH ||
		     scene.lx + scene.lw > scene.cw || scene.ly + scene.lh > scene.ch) continue;
		scene.ok = true;
		printf("[q2-n64] cartridge scene %s\n", path.c_str());
		break;
	}
	return scene;
}

// The Q2 Pod theme, as it hands a card game its pop-up's look (Q2_POPUP, patch/games.c popup_env):
// "<style> <box> <frame> <title> <text> <pick> <pick_text>", RRGGBB as the screen shows them. The
// box is the theme's background (its paper in Light Mode), pick its accent. Without it (an older
// firmware, a test run) the player's own dark colours.
struct PodTheme { u32 box = kBackground, title = kText, text = kDim, pick = 0x8a8f99; bool light = false; };

PodTheme ReadPodTheme()
{
	PodTheme t;
	const char *env = getenv("Q2_POPUP");
	if (!env) return t;
	char style[16];
	unsigned c[6];
	if (sscanf(env, "%15s %x %x %x %x %x %x", style, &c[0], &c[1], &c[2], &c[3], &c[4], &c[5]) != 7) return t;
	t.box = c[0] & 0xffffff, t.title = c[2] & 0xffffff, t.text = c[3] & 0xffffff, t.pick = c[4] & 0xffffff;
	const unsigned lum = ((t.box >> 16 & 255) * 3 + (t.box >> 8 & 255) * 6 + (t.box & 255)) / 10;
	t.light = lum > 128;
	return t;
}

// The backdrop: the theme's background, a touch lighter at the top, and a soft pool of its accent's
// light behind the console so the dark console stands out on a dark theme.
void ThemeBackdrop(std::vector<u32> &out, const PodTheme &t)
{
	out.resize(kW * kH);
	const u32 top = Mix(t.box, t.light ? 0x000000 : 0xffffff, t.light ? 10 : 12);
	const u32 glow = t.light ? Mix(t.box, t.pick, 60) : Mix(Mix(t.box, 0xffffff, 60), t.pick, 120);
	const float strength = t.light ? 0.45f : 0.6f;
	for (int y = 0; y < kH; ++y)
	{
		const u32 base = Mix(top, t.box, y * 256 / kH);
		for (int x = 0; x < kW; ++x)
		{
			const float dx = (x - kW / 2) / 215.0f, dy = (y - 212) / 150.0f, r2 = dx * dx + dy * dy;
			const float k = r2 >= 1 ? 0 : (1 - r2) * (1 - r2) * strength;
			out[y * kW + x] = Mix(base, glow, (unsigned)(k * 256));
		}
	}
}

// The cartridge for a game: the photographed shell with its label pasted in (round top corners,
// shaded as lit from above), or the drawn one. Gives its size
// and where the label is in it.
struct CartGeom { int cw, ch, lx, ly, lw, lh; };

CartGeom CartFor(std::vector<u32> &cart, const std::vector<u32> &label_in, const u32 *art_px, unsigned aw,
                 unsigned ah, bool art, const std::string &name, std::vector<u32> *label_out = nullptr)
{
	using namespace slot;
	const SlotScene &scene = LoadSlotScene();
	const bool photo = scene.ok && !getenv("Q2N64_DRAWN_CONSOLE");
	std::vector<u32> label = label_in;
	if (photo)
	{
		const CartGeom g{scene.cw, scene.ch, scene.lx, scene.ly, scene.lw, scene.lh};
		if (label.empty()) MakeLabelFrom(label, art_px, aw, ah, art, name, g.lw, g.lh);
		cart = scene.cart;
		for (int y = 0; y < g.lh; ++y)
			for (int x = 0; x < g.lw; ++x)
			{
				const int r = 3, cx0 = x < r ? r - x : x >= g.lw - r ? x - (g.lw - 1 - r) : 0, cy0 = y < r ? r - y : 0;
				if (cx0 && cy0 && cx0 * cx0 + cy0 * cy0 > r * r) continue;
				u32 &p = cart[(g.ly + y) * g.cw + g.lx + x];
				if ((p >> 24) < 200) continue;
				// Printed paper under the room's light: a little darker than the screen shows it,
				// lit from above.
				u32 c = Mix(label[y * g.lw + x], 0x000000, 20 + y * 30 / g.lh);
				p = 0xff000000u | c;
			}
		if (label_out) *label_out = label;
		return g;
	}
	if (label.empty()) MakeLabelFrom(label, art_px, aw, ah, art, name, kLabelW, kLabelH);
	MakeCart(cart, label);
	if (label_out) *label_out = label;
	return {kCartW, kCartH, kLabelX, kLabelY, kLabelW, kLabelH};
}

// Cover Flow's dresser (cover_set_dresser): each game shown as its cartridge, as wide as a cover.
void DressAsCart(const uint32_t *art, unsigned w, unsigned h, bool has_art, const char *name, uint32_t *out,
                 unsigned *ow, unsigned *oh)
{
	std::vector<u32> cart;
	std::string stem = name;
	if (size_t dot = stem.rfind('.'); dot != std::string::npos) stem.resize(dot);
	const CartGeom g = CartFor(cart, {}, art, w, h, has_art, stem);
	const int dw = COVER_SIZE, dh = std::min(COVER_SIZE, (int)lroundf(g.ch * (float)COVER_SIZE / g.cw));
	for (int y = 0; y < dh; ++y)
		for (int x = 0; x < dw; ++x)
			out[y * dw + x] = slot::Sample(cart.data(), g.cw, g.ch, (x + 0.5f) * g.cw / dw, (y + 0.5f) * g.ch / dh);
	*ow = (unsigned)dw;
	*oh = (unsigned)dh;
}

// Plays the insert. from_cover: the screen shows Cover Flow with this game in the middle, and
// its cover becomes the cartridge; otherwise the cartridge comes down from above. Leaves the
// last frame (cartridge seated, light on, "Loading") on the screen.
void PlayCartridgeInsert(const fs::path &rom, bool from_cover)
{
	using namespace slot;
	const SlotScene &scene = LoadSlotScene();
	const bool photo = scene.ok && !getenv("Q2N64_DRAWN_CONSOLE");

	// The cartridge and where its label is in it.
	std::vector<u32> label, cart;
	MakeLabel(label, rom, photo ? scene.lw : kLabelW, photo ? scene.lh : kLabelH);
	const CartGeom g = CartFor(cart, label, nullptr, 0, 0, false, rom.stem().string());
	const int cw = g.cw, ch = g.ch, lx = g.lx, ly = g.ly, lw = g.lw, lh = g.lh;
	float seat_x, seat_y, hover_y;
	if (photo) seat_x = (float)scene.seat_x, seat_y = (float)scene.seat_y, hover_y = (float)scene.hover_y;
	else seat_x = (kW - kCartW) / 2.0f, seat_y = (float)kSeatedY, hover_y = (float)kHoverY;
	const std::vector<u32> before(gCanvas, gCanvas + kW * kH);
	const PodTheme theme = ReadPodTheme();
	// The photographed console over the theme's backdrop, put together once.
	std::vector<u32> stage;
	if (photo)
	{
		ThemeBackdrop(stage, theme);
		for (int i = 0; i < kW * kH; ++i)
		{
			const u32 p = scene.plate[i];
			const unsigned a = p >> 24;
			if (a) stage[i] = Mix(stage[i], p & 0xffffff, a + (a >> 7));
		}
	}

	// Where the selected cover is now; the cartridge starts with its label over it.
	const std::string covers = (gDataDir / "Covers").string();
	int cov_x = (kW - cw) / 2, cov_y = -ch, cov_w = cw, cov_h = ch;
	const u32 *cover_px = nullptr;
	unsigned cover_w = 0, cover_h = 0;
	if (from_cover)
	{
		cover_centre_rect(rom.parent_path().c_str(), covers.c_str(), rom.filename().c_str(), &cov_x, &cov_y, &cov_w, &cov_h);
		cover_image(rom.parent_path().c_str(), covers.c_str(), rom.filename().c_str(), &cover_px, &cover_w, &cover_h);
	}
	// The cartridge's rectangle at the start. Cover Flow shows each game as its cartridge (dressed):
	// it starts where that one is, at its size. Otherwise its label starts over the cover.
	const bool dressed = from_cover && gCartFlow;
	if (dressed) cover_px = nullptr;   // nothing to dissolve: it is the cartridge already
	const float s0 = dressed ? (float)cov_w / cw : from_cover ? (float)cov_w / lw : 1.0f;
	const float start_x = dressed ? (float)cov_x : from_cover ? cov_x - lx * s0 : seat_x;
	const float start_y = dressed ? (float)cov_y : from_cover ? cov_y + (cov_h - lh * s0) / 2 - ly * s0 : (float)-ch;

	const std::vector<int16_t> clunk = Clunk();
	size_t clunk_sent = 0;
	bool clunked = false;
	const std::string title = Fit(rom.stem().string(), 20, kW - 2 * CornerInset(14, 36, 16));
	const u32 backdrop = photo ? stage[kW * 30 + kW / 2] : 0x1a1b20;
	const u32 ink = photo ? theme.title : kText, ink_dim = photo ? theme.text : kDim;

	// The timeline, in ms: the cover turns into the cartridge as the console appears (0-340),
	// a breath (340-460), the drop (460-720), the clunk and the light (720), the name (720-1000).
	const unsigned kMorph = 340, kDrop = 460, kSeat = 720, kEnd = 1250;
	ClearInput();
	const uint64_t t0 = NowMs();
	for (;;)
	{
		if (q2_quitting) return;
		PumpEvents();
		const Nav nav = TakeNav();
		unsigned ms = (unsigned)(NowMs() - t0);
		if (nav.select || nav.back || nav.tap || nav.step || nav.x) ms = kEnd;   // skip to the end
		if (ms >= kEnd) ms = kEnd;

		const float morph = EaseOut(std::min(1.0f, ms / (float)kMorph));
		// The console shakes once at the clunk.
		int shake = 0;
		if (ms >= kSeat && ms < kSeat + 200)
		{
			const float u = (ms - kSeat) / 200.0f;
			shake = (int)lroundf((photo ? 3.0f : 4.0f) * (1 - u) * (1 - u) * cosf(u * 3.0f * (float)M_PI));
		}
		const unsigned light = ms < kSeat ? 0 : (unsigned)std::min(256u, (ms - kSeat) * 256 / 140);
		const unsigned fade = (unsigned)(morph * 256);
		// The scene behind the cartridge, Cover Flow fading into it. The photographed console
		// fades in where it stands; the drawn one rises from below the screen.
		auto plate_row = [&](int y) { return stage.data() + std::clamp(y - shake, 0, kH - 1) * kW; };
		for (int y = 0; y < kH; ++y)
		{
			u32 *row = gCanvas + y * kW;
			const u32 *old = before.data() + y * kW;
			if (photo)
			{
				const u32 *pl = plate_row(y);
				for (int x = 0; x < kW; ++x) row[x] = fade >= 256 ? pl[x] : Mix(old[x], pl[x], fade);
			}
			else
			{
				const u32 bg = Mix(0x1a1b20, 0x08080a, y * 256 / kH);
				for (int x = 0; x < kW; ++x) row[x] = fade >= 256 ? bg : Mix(old[x], bg, fade);
			}
		}
		const int console_dy = photo ? 0 : (int)((1 - morph) * 130) + shake;
		if (!photo) DrawConsoleBack(console_dy);

		// The cartridge: scale, place and fade in over the morph; hover; drop with gravity.
		float cx, cy, scale;
		if (ms < kMorph)
		{
			scale = Lerp(s0, 1.0f, morph);
			cx = Lerp(start_x, seat_x, morph);
			cy = Lerp(start_y, hover_y, morph);
		}
		else
		{
			scale = 1.0f;
			cx = seat_x;
			if (ms < kDrop) cy = hover_y - 5.0f * sinf((ms - kMorph) / (float)(kDrop - kMorph) * (float)M_PI);
			else if (ms < kSeat) { const float u = (ms - kDrop) / (float)(kSeat - kDrop); cy = Lerp(hover_y, seat_y, u * u); }
			else cy = seat_y;
		}
		cy += ms >= kSeat ? shake : 0;
		const unsigned body_alpha = from_cover && !dressed ? (unsigned)(std::min(1.0f, morph * 1.4f) * 256) : 256;
		if (body_alpha < 256)
		{
			// While it forms: the label at full strength, the shell fading in around it.
			Blit(cart.data(), cw, ch, cx, cy, cw * scale, ch * scale, body_alpha);
			Blit(label.data(), lw, lh, cx + lx * scale, cy + ly * scale, lw * scale, lh * scale, 256 - body_alpha);
		}
		else Blit(cart.data(), cw, ch, cx, cy, cw * scale, ch * scale, 256);
		// The cover itself, whole, dissolving into the label.
		if (cover_px && ms < kMorph)
		{
			const float llx = cx + lx * scale, lly = cy + ly * scale, llw = lw * scale, llh = lh * scale;
			const float fit = std::min(llw / cover_w, llh / cover_h);
			const float w = Lerp((float)cov_w, cover_w * fit, morph), h = Lerp((float)cov_h, cover_h * fit, morph);
			Blit(cover_px, (int)cover_w, (int)cover_h, llx + (llw - w) / 2, lly + (llh - h) / 2, w, h,
			     (unsigned)((1 - morph) * 256));
		}
		if (photo)
		{
			// The console in front of the cartridge: below the slot line, the plate again.
			if (ms >= kDrop)
				for (int y = std::max(0, scene.slot_y + shake); y < kH; ++y)
				{
					const u32 *pl = plate_row(y);
					for (int x = std::max(0, (int)cx - 1); x < std::min(kW, (int)ceilf(cx + cw) + 1); ++x) gCanvas[y * kW + x] = pl[x];
				}
			// The power light: orange-red, glowing on the console round it.
			if (light)
			{
				const int lcx = scene.led_x + scene.led_w / 2, lcy = scene.led_y + scene.led_h / 2 + shake;
				FillRound(lcx - scene.led_w, lcy - 4, 2 * scene.led_w, 12, 6, 0xff5a28, light * 14 / 256);
				FillRound(lcx - scene.led_w * 2 / 3, lcy - 2, scene.led_w * 4 / 3, 8, 4, 0xff5a28, light * 22 / 256);
				FillRound(scene.led_x + 1, scene.led_y + 2 + shake, scene.led_w - 2, std::max(2, scene.led_h - 5), 2,
				          0xff6a34, light * 230 / 256);
				FillRound(scene.led_x + 4, scene.led_y + 3 + shake, scene.led_w - 8, 2, 1, 0xffc49a, light * 160 / 256);
			}
		}
		else DrawConsoleFront(console_dy, light);

		// The name, once it's in.
		if (ms >= kSeat)
		{
			const unsigned a = std::min(256u, (ms - kSeat) * 256 / 280);
			TextCentred(kW / 2, 18, title.c_str(), Mix(backdrop, ink, a), 20);
			TextCentred(kW / 2, 46, T("Loading..."), Mix(backdrop, ink_dim, a), 16);
		}
		q2_present();

		// The clunk, fed to the sound queue as it has room, from the moment it seats.
		if (ms >= kSeat && !clunked) { clunked = true; q2_audio_reset(); q2_audio_set_rate(22050); }
		if (clunked && clunk_sent < clunk.size() / 2 && NowMs() - t0 < kSeat + 400)
		{
			const size_t n = std::min<size_t>(clunk.size() / 2 - clunk_sent, q2_audio_room());
			if (n) { q2_audio_write_lr(clunk.data() + clunk_sent * 2, (unsigned)n); clunk_sent += n; }
			q2_audio_service();
		}
		if (ms >= kEnd) break;
		q2_wait(q2_clock_ns() + 15000000ull);
	}
	ClearInput();
}

void ShowMessage(const char *title, const char *line)
{
	DrawFrame("N64", nullptr);
	TextCentred(kW / 2, 130, T(title), kN64Yellow, 20);
	if (line) TextCentred(kW / 2, 164, Fit(line, 16, kW - 60).c_str(), kText);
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
	// Some installers extract only the app folder. Seed the shared title without replacing
	// a user-supplied PNG or JPEG; the bundled image also serves as a read-only fallback.
	for (const char *name : {"title.png", "title.PNG", "title.jpg", "title.jpeg", "title.JPG"})
	{
		ec.clear();
		if (fs::exists(gDataDir / name, ec) || ec) return;
	}
	ec.clear();
	if (fs::is_regular_file(gAppDir / "title.png", ec))
	{
		fs::copy_file(gAppDir / "title.png", gDataDir / "title.png", fs::copy_options::none, ec);
		if (ec) printf("[q2-n64] could not install default title: %s\n", ec.message().c_str());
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
	if (onCard) gDataDir = "/mnt/mmc/.emuhub/q2-n64";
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
	q2l_init_app();   // the language Q2 Pod is set to; English without one
	gRomDir = onCard ? fs::path("/mnt/mmc/.emuhub/ROMs/n64") : gDataDir / "ROMs";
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
	LoadTitlePicture();
	// Cover Flow shows each game as its cartridge, the cover as its label (menu: Cartridge insert).
	if (gSettings.insert && !getenv("Q2N64_PLAINCOVERS")) { cover_set_dresser(DressAsCart); gCartFlow = true; }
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
	ShowMessage("N64", T("Starting..."));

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
		if (!direct_rom && gSettings.insert && !getenv("Q2N64_NOINSERT")) PlayCartridgeInsert(rom, gSettings.view == 0);
		else ShowMessage("Loading", rom.stem().string().c_str());
		if (q2_quitting) break;
		printf("[q2-n64] opening %s\n", rom.c_str());
		cover_release();   // the covers' memory goes to the game; they are read again from the cache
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
