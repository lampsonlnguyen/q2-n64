// SPDX-License-Identifier: GPL-2.0-or-later
// The boot intro: q2-n64/intro.q2v on the card, if it's there, plays once when the player
// starts, filling the screen (cropped to fit). tools/make-intro.py makes one from any video (the
// format is described there).
// Nothing is shipped: the clip is the owner's own.
#include "SysQ2/Intro.h"
#include "SysQ2/q2_platform.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>

namespace
{
struct Header
{
	char magic[4];
	uint16_t width, height, fps_num, fps_den;
	uint32_t frames, audio_rate;
	uint16_t channels;
	int16_t crop_x;   // where the crop sits: source pixels right (+) or left (-) of the middle
	uint32_t audio_frames;
};
static_assert(sizeof(Header) == 28, "packed layout");

constexpr int kViewW = 375, kViewH = 320;

// Any press (key, touch, controller button) skips the intro.
bool Skipped()
{
	Q2Event e;
	bool skip = false;
	while (q2_event(&e))
	{
		if ((e.kind == 'k' || e.kind == 't') && e.action == 'd') skip = true;
		if (e.kind == 'p' && q2_pad()->buttons) skip = true;
	}
	return skip || q2_quitting;
}
} // namespace

bool Q2_PlayIntro(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	Header h;
	const bool ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, "Q2V1", 4) && h.width && h.height &&
	                h.width <= kViewW && h.height <= kViewH && h.fps_num && h.fps_den && h.channels == 2 &&
	                // At most five minutes of sound at a rate the Q2 plays: a damaged header asked for
	                // gigabytes, and the player stopped at the allocation.
	                (!h.audio_frames || (h.audio_rate >= 8000 && h.audio_rate <= 192000 &&
	                                     h.audio_frames / h.audio_rate <= 300));
	if (!ok)
	{
		fprintf(stderr, "[q2-n64] %s isn't a Q2V1 intro\n", path);
		fclose(f);
		return false;
	}
	std::vector<int16_t> audio((size_t)h.audio_frames * 2);
	if (h.audio_frames && fread(audio.data(), 4, h.audio_frames, f) != h.audio_frames) audio.clear();

	const size_t pixels = (size_t)h.width * h.height;
	std::vector<uint16_t> frame(pixels, 0);
	std::vector<uint8_t> packed;
	std::vector<uint16_t> delta(pixels);
	uint32_t *canvas = q2_canvas();
	std::fill(canvas, canvas + kViewW * kViewH, 0u);
	// Filling the screen: the picture scaled up until it covers the 375x320 view, its middle
	// kept and what overhangs cropped (a 16:9 clip loses its sides, a 4:3 one a little top and
	// bottom), sampled bilinearly; the clip can move the crop sideways (crop_x). Q2N64_INTRO_FIT=1
	// shows it whole instead, black around it.
	const bool fit = getenv("Q2N64_INTRO_FIT") != nullptr;
	const float scale = fit ? std::min((float)kViewW / h.width, (float)kViewH / h.height)
	                        : std::max((float)kViewW / h.width, (float)kViewH / h.height);
	const int out_w = std::min(kViewW, (int)(h.width * scale + 0.5f)), out_h = std::min(kViewH, (int)(h.height * scale + 0.5f));
	const int ox = (kViewW - out_w) / 2, oy = (kViewH - out_h) / 2;
	// Per output column and row: the two source pixels either side and the weight of the second.
	struct Tap { uint16_t a, b; uint16_t w; };
	// The crop's place across: the middle, moved by the clip's crop_x (make-intro.py --crop-x), kept
	// inside the picture.
	const float slack = std::max(0.0f, (h.width * scale - out_w) / 2 / scale);   // source px either way
	const float shift = fit ? 0.0f : std::clamp((float)h.crop_x, -slack, slack);
	auto taps = [&](int n, int src_n, float moved) {
		std::vector<Tap> t(n);
		const float left = (n - src_n * scale) / 2 - moved * scale;   // where the scaled picture starts: < 0 when cropped
		for (int i = 0; i < n; ++i)
		{
			const float s = (i + 0.5f - left) / scale - 0.5f;
			const float c = std::clamp(s, 0.0f, (float)src_n - 1);
			const int a = (int)c;
			t[i] = {(uint16_t)a, (uint16_t)std::min(a + 1, src_n - 1), (uint16_t)((c - a) * 256)};
		}
		return t;
	};
	const std::vector<Tap> cols = taps(out_w, h.width, shift), rows = taps(out_h, h.height, 0);
	std::vector<uint32_t> rgb(pixels);

	if (!audio.empty()) q2_audio_set_rate(h.audio_rate);
	size_t audio_sent = 0;
	const uint64_t start = q2_clock_ns();
	const uint64_t frame_ns = 1000000000ull * h.fps_den / h.fps_num;
	bool done = false;
	for (uint32_t i = 0; i < h.frames && !done; ++i)
	{
		uint32_t size;
		if (fread(&size, 4, 1, f) != 1 || size > pixels * 4) break;
		packed.resize(size);
		if (fread(packed.data(), 1, size, f) != size) break;
		uLongf out = pixels * 2;
		if (uncompress(reinterpret_cast<Bytef *>(delta.data()), &out, packed.data(), size) != Z_OK || out != pixels * 2) break;
		for (size_t p = 0; p < pixels; ++p) frame[p] ^= delta[p];

		// RGB565 to RGB888, then scaled into the view.
		for (size_t p = 0; p < pixels; ++p)
		{
			const uint32_t c = frame[p];
			const uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
			rgb[p] = (r << 19 | (r >> 2) << 16) | (g << 10 | (g >> 4) << 8) | (b << 3 | b >> 2);
		}
		auto lerp = [](uint32_t a, uint32_t b, unsigned w) {
			const uint32_t rb = ((a & 0xff00ff) * (256 - w) + (b & 0xff00ff) * w) >> 8;
			const uint32_t g = ((a & 0x00ff00) * (256 - w) + (b & 0x00ff00) * w) >> 8;
			return (rb & 0xff00ff) | (g & 0x00ff00);
		};
		for (int y = 0; y < out_h; ++y)
		{
			const Tap ty = rows[y];
			const uint32_t *r0 = rgb.data() + (size_t)ty.a * h.width, *r1 = rgb.data() + (size_t)ty.b * h.width;
			uint32_t *dst = canvas + (oy + y) * kViewW + ox;
			for (int x = 0; x < out_w; ++x)
			{
				const Tap tx = cols[x];
				dst[x] = lerp(lerp(r0[tx.a], r0[tx.b], tx.w), lerp(r1[tx.a], r1[tx.b], tx.w), ty.w);
			}
		}

		// Wait for the frame's time, keeping about 0.15 s of sound queued ahead.
		const uint64_t due = start + frame_ns * i;
		for (;;)
		{
			if (!audio.empty())
			{
				const uint64_t now = q2_clock_ns();
				const size_t want = std::min<size_t>(h.audio_frames, (size_t)((now - start + 150000000ull) * h.audio_rate / 1000000000ull));
				const size_t room = q2_audio_room();
				const size_t n = std::min(want > audio_sent ? want - audio_sent : 0, room);
				if (n) { q2_audio_write_lr(audio.data() + audio_sent * 2, (unsigned)n); audio_sent += n; }
				q2_audio_service();
			}
			if (Skipped()) { done = true; break; }
			const uint64_t now = q2_clock_ns();
			if (now >= due) break;
			q2_wait(std::min<uint64_t>(due, now + 10000000ull));
		}
		if (!done) q2_present();
	}
	// Let the sound finish with the last frame held, unless skipped.
	if (!done && !audio.empty())
	{
		while (audio_sent < h.audio_frames || q2_audio_queued())
		{
			if (Skipped()) break;
			const size_t room = q2_audio_room();
			const size_t n = std::min(h.audio_frames - audio_sent, room);
			if (n) { q2_audio_write_lr(audio.data() + audio_sent * 2, (unsigned)n); audio_sent += n; }
			q2_audio_service();
			q2_wait(q2_clock_ns() + 10000000ull);
			if (!q2_audio_queued() && audio_sent >= h.audio_frames) break;
		}
	}
	q2_audio_reset();
	fclose(f);
	return true;
}
