// SPDX-License-Identifier: GPL-2.0-or-later
#include "SysQ2/DynarecMemory.h"
#include <cstdio>
#include <cstdlib>
#ifndef Q2_HOST
#include <sys/cachectl.h>
#include <sys/mman.h>
#include <cerrno>
#include <cstring>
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

// The code buffers, executable for certain: a fresh read-write-execute mapping in the
// program's own 256 MiB segment (so J/JAL from generated code reach the stubs), else the
// image's .q2dynarec space made executable with mprotect. A kernel that maps a segment with
// no file data through brk can leave it without execute permission on a CPU with
// execute-inhibit, and qemu wouldn't show it.
static u8 *Space()
{
	static u8 *space;
	if (space) return space;
	const size_t bytes = 6u * 1024 * 1024;
	const uintptr_t segment = (uintptr_t)&Q2_DynarecBuffer >> 28;
	for (uintptr_t hint : {(uintptr_t)0x02000000, (uintptr_t)0x06000000, (uintptr_t)0x0a000000})
	{
		void *p = mmap((void *)((segment << 28) | hint), bytes, PROT_READ | PROT_WRITE | PROT_EXEC,
		               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED) continue;
		if (((uintptr_t)p >> 28) == segment && (((uintptr_t)p + bytes - 1) >> 28) == segment)
		{
			fprintf(stderr, "[q2-n64] dynarec code space %p (mmap rwx)\n", p);
			return space = (u8 *)p;
		}
		munmap(p, bytes);
	}
	const int r = mprotect(q2_dynarec_space, bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
	fprintf(stderr, "[q2-n64] dynarec code space %p (image, mprotect %s)\n", (void *)q2_dynarec_space,
	        r ? strerror(errno) : "rwx");
	return space = q2_dynarec_space;
}

u8 *Q2_DynarecBuffer(u32 size)
{
	static unsigned next;
	const u32 slot = 3u * 1024 * 1024;
	if (size > slot) { fprintf(stderr, "dynarec buffer of %u bytes too large\n", size); abort(); }
	u8 *p = Space() + (next++ & 1) * slot;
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
