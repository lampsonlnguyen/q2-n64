// SPDX-License-Identifier: GPL-2.0-or-later
#include "SysQ2/DynarecMemory.h"
#include <cstdio>
#include <cstdlib>
#ifndef Q2_HOST
#include <sys/cachectl.h>
#endif

#ifndef Q2_HOST
// 2 x 3 MiB, zero-fill: the kernel only backs the pages the recompiler writes.
// The section is "awx" so lld gives it its own RWX PT_LOAD segment next to the text.
__asm__(".pushsection .q2dynarec,\"awx\",@nobits\n"
        ".balign 4096\n"
        ".globl q2_dynarec_space\n"
        "q2_dynarec_space:\n"
        ".space 6291456\n"
        ".popsection\n");
extern "C" u8 q2_dynarec_space[];

u8 *Q2_DynarecBuffer(u32 size)
{
	static unsigned next;
	const u32 slot = 3u * 1024 * 1024;
	if (size > slot) { fprintf(stderr, "dynarec buffer of %u bytes too large\n", size); abort(); }
	u8 *p = q2_dynarec_space + (next++ & 1) * slot;
	if (((uintptr_t)p >> 28) != ((uintptr_t)&Q2_DynarecBuffer >> 28)) {
		fprintf(stderr, "dynarec buffer %p is outside the text segment\n", (void *)p);
		abort();
	}
	return p;
}

// Called by CodeBufferManagerPSP after each block, replacing the PSP's privileged
// 'cache' loop: write back the data cache and invalidate the instruction cache.
extern "C" void _DaedalusICacheInvalidate(const void *address, u32 length)
{
	cacheflush(const_cast<void *>(address), (int)length, BCACHE);
}
#endif
