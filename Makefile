# N64 for Q2 Pod. See README.md for the toolchain (Q2 sysroot + libc++).
#   make deps     fetch DaedalusX64 (pinned) and apply patches/daedalus-q2.patch
#   make          dist/n64.zip, the SD-card install (.n64/)
#   make check    MIPS CPU test ROMs under qemu-mipsel (needs N64_TESTS=PeterLemon/N64 checkout)
Q2_SYSROOT ?= $(HOME)/.cache/q2/sysroot
Q2_LIBCXX ?= $(HOME)/.cache/q2/libcxx
Q2_ROOTFS ?= $(HOME)/.cache/q2/src/root
N64_TESTS ?= ../N64

all:
	Q2_SYSROOT=$(Q2_SYSROOT) Q2_LIBCXX=$(Q2_LIBCXX) bash tools/build.sh
	bash tools/package.sh

deps:
	bash tools/fetch-deps.sh

check:
	TESTS="CPUTest/CPU/*/*.N64" python3 -I tests/cpu_tests.py dist/.n64/q2-n64 $(Q2_ROOTFS) $(N64_TESTS)

clean:
	rm -rf build dist

.PHONY: all deps check clean
