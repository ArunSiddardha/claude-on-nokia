#!/bin/sh
# Gets the two public tools, adds the phone app and builds everything into ./tools. It never touches a phone.
set -e
cd "$(dirname "$0")"
for t in git make curl arm-none-eabi-gcc; do command -v "$t" >/dev/null || { echo "Missing: $t (see README)"; exit 1; }; done
mkdir -p tools workdir
B=$(brew --prefix 2>/dev/null || echo /usr/local)
export CPATH="$B/include${CPATH:+:$CPATH}" LIBRARY_PATH="$B/lib${LIBRARY_PATH:+:$LIBRARY_PATH}"
get() { [ -d "tools/$1" ] || { git clone -q "https://github.com/ilyakurdyukov/$1.git" "tools/$1"; git -C "tools/$1" checkout -q "$2"; }; }
get spreadtrum_flash 739cddb5817a6cca073be1d6e8048a321cf98f9f
get fpdoom 0311a6d5166a94066463ce65bad0d214daa394ed
if [ ! -d tools/fpdoom/flip ]; then
  git -C tools/fpdoom apply ../../phone/fpdoom.patch
fi
mkdir -p tools/fpdoom/flip
cp phone/flip/* tools/fpdoom/flip/
make -C tools/spreadtrum_flash
# built by hand: its Makefile passes a header to the compiler, which clang refuses
( cd tools/fpdoom/libc_server && cc -O2 -std=c99 -DUSE_LIBUSB=1 -o libc_server libc_server.c -lusb-1.0 )
make -C tools/fpdoom/pack_reloc
make -C tools/fpdoom/flip T117=1 LTO=0 TOOLCHAIN=arm-none-eabi
[ -f tools/t117_fdl1.bin ] || curl -fsSL -o tools/t117_fdl1.bin https://github.com/ilyakurdyukov/spreadtrum_flash/releases/download/1.20260403/t117_fdl1.bin
echo "Built. Next: put keymap.bin and pinmap.bin for your phone in ./workdir (see README)."
