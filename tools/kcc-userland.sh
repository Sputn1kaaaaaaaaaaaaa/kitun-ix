#!/bin/sh
# Rebuild the C library, every user program and the C toolchain itself with
# kcc (compiler, assembler, linker and ar), replacing the gcc-built binaries
# in build directory $2. Used by `make test-kcc`.
#   usage: tools/kcc-userland.sh path/to/host/kcc build-dir
set -e
KCC=$1
B=$2
O=$B/kcc-obj
CC="$KCC -nostdinc -Itoolchain/include -Ilibc/include -Iinclude"
rm -rf $O
mkdir -p $O/libc $O/toolchain
for f in libc/*.c lib/fmt.c libc/syscall.S libc/crt0.S; do
    b=$(basename $f)
    $CC -c -o $O/libc/${b%.*}.o $f
done
mv $O/libc/crt0.o $O/crt0.o
$KCC --ar rcs $O/libc.a $O/libc/*.o
for f in $(find user -name '*.c'); do
    n=$(basename $f .c)
    d=bin
    [ $n = init ] && d=sbin
    $CC -nostdlib -o $B/$d/$n $O/crt0.o $f $O/libc.a
done
for f in toolchain/*.c; do
    $CC -c -o $O/toolchain/$(basename $f .c).o $f
done
$KCC -nostdlib -o $B/bin/cc $O/crt0.o $O/toolchain/*.o $O/libc.a
# the image's /usr/lib gets the kcc-built libc too
cp $O/libc.a $B/libc.a
cp $O/crt0.o $B/u/crt0.o
touch $B/bin/* $B/sbin/*
echo "kcc: rebuilt libc, $(find user -name '*.c' | wc -l) programs and cc"
