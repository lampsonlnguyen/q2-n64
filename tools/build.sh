#!/usr/bin/env bash
# Builds the Q2 N64 player (DaedalusX64 core + the Q2 platform in src/) with clang + ld.lld.
#   DAEDALUS_SRC=deps/daedalus Q2_SYSROOT=... Q2_LIBCXX=... GLM_SRC=deps/glm ZLIB_SRC=deps/zlib \
#     bash tools/build.sh            -> dist/.n64/q2-n64 and dist/n64.zip
#   HOST=1 bash tools/build.sh       -> build/host/q2-n64-host (x86-64, interpreter, for tests)
# Every object is nan2008/FR=1; at run time the app uses only the Q2's libc, libm, libpthread,
# libdl, libgcc_s, libatomic, libz and libasound (libc++ is linked statically).
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
dsrc="${DAEDALUS_SRC:-$root/deps/daedalus}/Source"
glm="${GLM_SRC:-$root/deps/glm}"
zlib="${ZLIB_SRC:-$root/deps/zlib}"
[ -f "$dsrc/Core/CPU.cpp" ] || { echo "Missing DaedalusX64 sources in $dsrc (run tools/fetch-deps.sh)" >&2; exit 2; }
jobs="${JOBS:-$(nproc)}"

defs=(-DDAEDALUS_Q2 -DDAEDALUS_POSIX -DDAEDALUS_GL -DDAEDALUS_ENDIAN_LITTLE -DDAEDALUS_SILENT
      -DDAEDALUS_ACCURATE_TMEM '-DDAEDALUS_CONFIG_VERSION="Q2"' "-DQ2N64_VERSION=\"$(cat "$root/VERSION" 2>/dev/null)-$(git -C "$root" rev-parse --short HEAD 2>/dev/null)\"" -D_USE_MATH_DEFINES -DNDEBUG)
inc=(-I"$root/src" -I"$dsrc" -isystem "$glm" -isystem "$zlib")
if [ -n "${HOST:-}" ]; then
    out=build/host${HOST_SAN:+-san}
    cc=(clang -g -O1 ${HOST_SAN:-})
    cxx=(clang++ -g -O1 -std=gnu++23 ${HOST_SAN:-})
    arch_files=("$dsrc"/DynaRec/dummy/*.cpp)
    libs=(-lpthread -lz -ldl)
    binary=$out/q2-n64-host
    defs+=(-DQ2_HOST)
else
    sysroot="${Q2_SYSROOT:?Q2 sysroot with glibc 2.28 headers and the Q2 libraries in lib/}"
    libcxx="${Q2_LIBCXX:?libc++ install prefix built for mipsel nan2008}"
    out=build/q2
    # As Q2-PSXEmu: the program is not PIE (--image-base below), so its own code is built
    # non-PIC (-mabicalls -fno-pic: direct jal and %hi/%lo addresses instead of a GOT load
    # and a jalr through $t9 for every call and global), with no stack protector.
    flags=(--target=mipsel-linux-gnu "--sysroot=$sysroot" -march=mips32r2 -mabi=32 -mfp64 -mnan=2008 -mabs=2008
           -mabicalls -fno-pic -G0 -O2 -fno-stack-protector -ffunction-sections -fdata-sections -D_GNU_SOURCE ${Q2_CFLAGS:-})
    cc=(clang "${flags[@]}")
    cxx=(clang++ "${flags[@]}" -std=gnu++23 -nostdinc++ -isystem "$libcxx/include/c++/v1" -fno-rtti)
    arch_files=("$dsrc"/DynaRec/mips/*.cpp "$dsrc"/DynaRec/mips/DynaRecStubs.S)
    defs+=(-DDAEDALUS_ENABLE_DYNAREC -DDAEDALUS_ENABLE_OS_HOOKS)
    binary=dist/.n64/q2-n64
fi
mkdir -p "$out/obj" "$(dirname "$binary")"

core=(
  Core/CPU.cpp Core/DMA.cpp Core/Dynamo.cpp Core/FlashMem.cpp Core/Interpret.cpp Core/Interrupt.cpp
  Core/Memory.cpp Core/PIF.cpp Core/R4300.cpp Core/RDRam.cpp Core/ROM.cpp Core/ROMImage.cpp
  Core/RSP_HLE.cpp Core/Save.cpp Core/TLB.cpp
  Debug/DebugLog.cpp Debug/Dump.cpp Debug/PrintOpCode.cpp Debug/Registers.cpp
  DynaRec/BranchType.cpp DynaRec/DynaRecProfile.cpp DynaRec/Fragment.cpp DynaRec/FragmentCache.cpp
  DynaRec/IndirectExitMap.cpp DynaRec/StaticAnalysis.cpp DynaRec/TraceRecorder.cpp
  Graphics/ColourValue.cpp Graphics/HvqmTask.cpp Graphics/JpegTask.cpp Graphics/TextureTransform.cpp
  HLEAudio/ABI1.cpp HLEAudio/ABI2.cpp HLEAudio/ABI3.cpp HLEAudio/ABI3mp3.cpp HLEAudio/AudioBuffer.cpp
  HLEAudio/ABI_ADPCM.cpp HLEAudio/ABI_Buffers.cpp HLEAudio/ABI_Filters.cpp HLEAudio/ABI_MixerInterleave.cpp
  HLEAudio/ABI_Resample.cpp HLEAudio/ENV_Mixer.cpp HLEAudio/HLEAudioState.cpp HLEAudio/HLEMain.cpp
  HLEGraphics/BaseRenderer.cpp HLEGraphics/CachedTexture.cpp HLEGraphics/ConvertImage.cpp
  HLEGraphics/ConvertTile.cpp HLEGraphics/DLDebug.cpp HLEGraphics/DLParser.cpp HLEGraphics/Microcode.cpp
  HLEGraphics/RDP.cpp HLEGraphics/RDPStateManager.cpp HLEGraphics/TextureCache.cpp
  HLEGraphics/TextureInfo.cpp HLEGraphics/TMEM.cpp HLEGraphics/uCodes/Ucode.cpp
  Interface/ConfigOptions.cpp Interface/Cheats.cpp Interface/Preferences.cpp Interface/RomDB.cpp
  Interface/SaveState.cpp
  OSHLE/OS.cpp OSHLE/patch.cpp
  RomFile/RomFile.cpp RomFile/RomFileCache.cpp RomFile/RomFileMemory.cpp RomFile/RomFileUncompressed.cpp
  RomFile/ROMBuffer.cpp RomFile/RomSettings.cpp
  System/CompressedStream.cpp System/SystemInit.cpp System/Thread/Posix/Thread.cpp System/Timing/Posix/Timing.cpp
  Utility/CRC.cpp Utility/FastMemcpy.cpp Utility/FramerateLimiter.cpp Utility/Hash.cpp Utility/IniFile.cpp
  Utility/MemoryHeap.cpp Utility/Paths.cpp Utility/Profiler.cpp Utility/Stream.cpp Utility/StringUtil.cpp
  Utility/Timer.cpp Utility/Translate.cpp
)
files=()
for f in "${core[@]}"; do files+=("$dsrc/$f"); done
files+=("${arch_files[@]}")
files+=(src/SysQ2/*.cpp src/SysQ2/*.c)

compile() {
    local f=$1 o="$out/obj/$(echo "${1#$root/}" | tr '/.' '__').o"
    if [ -f "$o" ] && [ "$o" -nt "$f" ] && [ -z "${FORCE:-}" ]; then echo "$o"; return; fi
    case "$f" in
        *.c) "${cc[@]}" "${defs[@]}" "${inc[@]}" -std=gnu11 -Wall -c "$f" -o "$o" ;;
        # The dynarec stubs use absolute addresses (non-PIE program), as C and C++ now do.
        *.S) "${cc[@]}" ${HOST:+} $([ -z "${HOST:-}" ] && echo -fno-pic) "${defs[@]}" "${inc[@]}" -I"$root/src/SysQ2" -c "$f" -o "$o" ;;
        # The hot paths at -O3, as Q2-PSXEmu builds its core: the R4300 core and dynarec,
        # display lists and textures, audio microcode, and the rasteriser.
        */Core/*|*/DynaRec/*|*/HLEGraphics/*|*/HLEAudio/*|*/RendererQ2.cpp|*/NativeTextureQ2.cpp)
             "${cxx[@]}" -O3 "${defs[@]}" "${inc[@]}" -w -c "$f" -o "$o" ;;
        *)   "${cxx[@]}" "${defs[@]}" "${inc[@]}" -w -c "$f" -o "$o" ;;
    esac || { echo "FAILED $f" >&2; return 1; }
    echo "$o"
}
export -f compile
export out root
export CC_LINE=""
objs=()
fail=0
# Compile in parallel, collecting object names.
tmp=$(mktemp)
printf '%s\n' "${files[@]}" | (
  i=0
  for f in $(cat); do
    ( compile "$f" >> "$tmp" ) || echo FAIL >> "$tmp.fail" &
    i=$((i+1)); if [ $((i % jobs)) = 0 ]; then wait; fi
  done; wait )
if [ -f "$tmp.fail" ]; then rm -f "$tmp" "$tmp.fail"; echo "Build failed" >&2; exit 1; fi
mapfile -t objs < "$tmp"; rm -f "$tmp"

if [ -n "${HOST:-}" ]; then
    clang++ -g ${HOST_SAN:-} -o "$binary" "${objs[@]}" "${libs[@]}"
    # The rasteriser test: every object but the front end, plus tests/raster_test.cpp.
    test_objs=()
    for o in "${objs[@]}"; do case "$o" in *Q2Frontend*) ;; *) test_objs+=("$o") ;; esac; done
    for t in raster hle; do
        "${cxx[@]}" "${defs[@]}" "${inc[@]}" -w -c tests/${t}_test.cpp -o "$out/obj/${t}_test.o"
        clang++ -g ${HOST_SAN:-} -o "$out/$t-test" "${test_objs[@]}" "$out/obj/${t}_test.o" "${libs[@]}"
        echo "Built $out/$t-test"
    done
else
    ld.lld -m elf32ltsmip -e __start --dynamic-linker /lib/ld-linux-mipsn8.so.1 --image-base=0x400000 \
        -z noexecstack --hash-style=sysv --eh-frame-hdr --gc-sections --build-id=none ${Q2_STRIP:--s} -L"$sysroot/lib" \
        -o "$binary" "${objs[@]}" "$libcxx/lib/libc++.a" "$libcxx/lib/libc++abi.a" \
        -lpthread -lm -ldl -lc -lgcc_s -latomic -lz -lasound "$sysroot/lib/ld-linux-mipsn8.so.1" \
        2> >(grep -v "linking abicalls code with non-abicalls" >&2) || { rm -f "$binary"; echo "Link failed" >&2; exit 1; }
    if [ -n "${RASTER_TEST:-}" ]; then
        # The rasteriser test for the Q2 (or qemu-mipsel): every object but the front end.
        test_objs=()
        for o in "${objs[@]}"; do case "$o" in *Q2Frontend*) ;; *) test_objs+=("$o") ;; esac; done
        for t in raster hle; do
            "${cxx[@]}" "${defs[@]}" "${inc[@]}" -w -c tests/${t}_test.cpp -o "$out/obj/${t}_test.o"
            ld.lld -m elf32ltsmip -e __start --dynamic-linker /lib/ld-linux-mipsn8.so.1 --image-base=0x400000 \
                -z noexecstack --hash-style=sysv --eh-frame-hdr --gc-sections --build-id=none -L"$sysroot/lib" \
                -o "$out/$t-test" "${test_objs[@]}" "$out/obj/${t}_test.o" "$libcxx/lib/libc++.a" "$libcxx/lib/libc++abi.a" \
                -lpthread -lm -ldl -lc -lgcc_s -latomic -lz -lasound "$sysroot/lib/ld-linux-mipsn8.so.1" \
                2> >(grep -v "linking abicalls code with non-abicalls" >&2)
            echo "Built $out/$t-test"
        done
    fi
fi
echo "Built $binary"
