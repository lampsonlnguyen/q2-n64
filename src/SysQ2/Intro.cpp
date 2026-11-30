// SPDX-License-Identifier: GPL-2.0-or-later
// The boot intro: q2-n64/intro.q2v on the card, if it's there, plays once when the player
// starts. tools/make-intro.py makes one from any video (the format is described there).
// Nothing is shipped: the clip is the owner's own.
#include "SysQ2/Intro.h"
#include "SysQ2/q2_platform.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
struct Header
{
	char magic[4];
	uint16_t width, height, fps_num, fps_den;
	uint32_t frames, audio_rate;
	uint16_t channels, reserved;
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
	                h.width <= kViewW && h.height <= kViewH && h.fps_num && h.fps_den && h.channels == 2;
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
	const int x0 = (kViewW - h.width) / 2, y0 = (kViewH - h.height) / 2;
	std::fill(canvas, canvas + kViewW * kViewH, 0u);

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

		// RGB565 to the 375x320 view, centred, with black around it.
		for (int y = 0; y < h.height; ++y)
		{
			const uint16_t *src = frame.data() + (size_t)y * h.width;
			uint32_t *dst = canvas + (y0 + y) * kViewW + x0;
			for (int x = 0; x < h.width; ++x)
			{
				const uint32_t c = src[x];
				const uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
				dst[x] = (r << 19 | (r >> 2) << 16) | (g << 10 | (g >> 4) << 8) | (b << 3 | b >> 2);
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
				const size_t room = 8192 - q2_audio_queued();
				const size_t n = std::min(want > audio_sent ? want - audio_sent : 0, room);
				if (n) { q2_audio_write(audio.data() + audio_sent * 2, (unsigned)n); audio_sent += n; }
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
			const size_t room = 8192 - q2_audio_queued();
			const size_t n = std::min(h.audio_frames - audio_sent, room);
			if (n) { q2_audio_write(audio.data() + audio_sent * 2, (unsigned)n); audio_sent += n; }
			q2_audio_service();
			q2_wait(q2_clock_ns() + 10000000ull);
			if (!q2_audio_queued() && audio_sent >= h.audio_frames) break;
		}
	}
	q2_audio_reset();
	fclose(f);
	return true;
}
