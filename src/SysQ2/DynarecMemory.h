// SPDX-License-Identifier: GPL-2.0-or-later
// Executable memory for the MIPS dynarec on the Q2.
#ifndef SYSQ2_DYNARECMEMORY_H_
#define SYSQ2_DYNARECMEMORY_H_
#include "Base/Types.h"
// Returns one of the two code buffers (primary, secondary) in turn. Both lie in an
// RWX segment of the program image, so the 26-bit J/JAL targets the generated code
// uses reach the program's text and the stubs (all below 0x10000000).
u8 *Q2_DynarecBuffer(u32 size);
#endif
