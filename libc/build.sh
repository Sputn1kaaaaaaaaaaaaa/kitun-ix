# Build the C library with Kitun-ix's own C compiler.
# Run it from an empty writable directory, e.g.:
#     mkdir /tmp/libc; cd /tmp/libc; sh /usr/src/libc/build.sh
# It leaves crt0.o and libc.a in the current directory. Link a program
# against them with:  cc -nostdlib -o prog crt0.o prog.c libc.a
echo compiling the C library...
cc -c /usr/src/libc/crt0.S /usr/src/libc/syscall.S /usr/src/libc/env.c /usr/src/libc/fmt.c /usr/src/libc/stdio.c /usr/src/libc/stdlib.c /usr/src/libc/string.c /usr/src/libc/syscalls.c /usr/src/libc/users.c
ar rcs libc.a env.o fmt.o stdio.o stdlib.o string.o syscall.o syscalls.o users.o
echo done: crt0.o libc.a
