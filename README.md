# Kitun-ix

NOTE: THIS IS A FULL OVERHAUL!

A small Unix-like operating system written from scratch for 32-bit x86 (i686).
The build produces a bootable CD image, `build/kitunix.iso`, meant to be run in
a virtual machine such as QEMU, VirtualBox or VMware, using BIOS/legacy boot.

Nothing third-party runs on the target. The boot loader, kernel, C library,
shell, utilities and the system's own C compiler are all part of this tree.

## Quick start

```
make            # builds build/kitunix.iso
make run        # boots it in QEMU (VGA window + serial console in this terminal),
                # with disk.img (64 MB, created blank on first run) as its hard disk
make test       # headless boots + automated checks: shell, PS/2 keyboard, users,
                # installing to a disk and persistence across reboots (checked with e2fsck)
```

The first time, the disk is blank and the system runs live from the CD. Log in
as `root` and run `setup` to install onto the disk. After it reboots, everything
you change is kept. `disk.img` lives outside `build/`, so `make clean` leaves it
alone. Delete it to start over.

Requirements on the build host: `gcc` with `-m32` support, GNU `ld`/`as`/`objcopy`,
`genisoimage` (or `mkisofs`), `tar`, `make`, `python3`, and `qemu-system-i386`
for running and testing. The build needs no cross compiler, GRUB or xorriso.

### Tested on
QEMU with TCG and with KVM, from 32 MB to 2 GB of RAM, booting from the ISO
(`-cdrom`) and directly from the kernel (`-kernel build/kernel.elf`).

### VirtualBox / VMware (not tested yet)
Create a VM of type "Other / Other (32-bit)" with at least 32 MB of RAM. Turn
EFI off (legacy BIOS boot), attach `build/kitunix.iso` as the optical drive,
and boot it. To keep changes, add a hard disk on an **IDE** controller (the
driver speaks ATA over the legacy IDE ports, not SATA/AHCI or NVMe), keep the CD
first in the boot order, and run `setup`. Disks above 2 GB are used only up to 2 GB.

## What's inside

| Layer | What it does |
|---|---|
| **Boot loader** (`boot/boot.S`) | El Torito no-emulation CD boot sector. It enables A20, collects the E820 memory map, and reads the kernel with INT 13h extensions. It copies the kernel above 1 MiB using unreal mode, enters protected mode, and jumps to the kernel with a Multiboot-style info block. The kernel is also Multiboot-compliant, so `qemu -kernel build/kernel.elf` works too. |
| **CPU** | GDT with ring-0 and ring-3 segments and a TSS. IDT with all CPU exceptions, the remapped 8259 PIC, and an `int 0x80` system call gate. |
| **Memory** | A bitmap physical frame allocator fed from the E820 map. Paging gives every process its own page directory. The kernel identity-maps 0–1 GiB with supervisor-only 4 MiB pages, and user space sits at 1–3 GiB with 4 KiB pages. The user stack grows on demand. The kernel heap uses kmalloc/kfree with coalescing. |
| **Processes** | Preemptive round-robin scheduling at 100 Hz. Implements `fork` (full address-space copy), `execve` (ELF32 loader, argv), `exit`, `waitpid`, zombies and reparenting to init, process groups, `kill`, and ignorable signals. Faulting programs are killed with SIGSEGV and don't bring down the system. |
| **Filesystem** | A VFS that caches directory trees in memory. Each tree is either RAM-only or backed by an **ext2** filesystem on disk, read and written by the kernel's own ext2 driver. Writes go to disk as each system call completes, so closing the VM window loses nothing. Mount points: `mount`/`umount` system calls, plus `statfs`. The live system comes from a ustar initrd linked into the kernel. `/dev` has `console`, `tty`, `null`, `zero`, `random` and the disks `hda`–`hdd`. `/proc` has `meminfo`, `uptime`, `cpuinfo`, `version`, `mounts` and `disks`. Also supports pipes, `dup`/`dup2`, `rename`, `unlink`, `rmdir` and `lseek`. |
| **Disk** | ATA/IDE driver (PIO, LBA28) that probes all four IDE positions and skips the CD drive, with a write-through sector cache. |
| **Drivers / TTY** | VGA text console with an ANSI escape parser (colors, cursor movement). 16550 serial console, mirrored for both input and output. PS/2 keyboard. CMOS RTC. PIT timer. The TTY has cooked mode with line editing (^C kills the foreground process group, plus ^D and ^U) and a raw mode. ACPI power-off and keyboard-controller reboot. |
| **libc** (`libc/`) | Syscall wrappers, stdio (buffered `FILE`, printf family), malloc on top of `sbrk` (segregated free lists with boundary tags), string functions, dirent, time, and environment variables (`environ`, `getenv`/`setenv`, `PATH` search). |
| **Users** | Real and effective uid/gid per process. Owner, group and mode on every file, checked on open, exec, path lookup, create, delete and rename. Supports setuid/setgid programs and the sticky bit. Syscalls: `setuid`, `setgid`, `chmod` and `chown`. The TTY has a no-echo mode for password entry. |
| **C toolchain** (`toolchain/`) | `cc`, a C compiler written for Kitun-ix, with its own preprocessor, assembler (`as`), linker (`ld`) and `ar`, all in one binary. It compiles C11 without floating point or `long long` to i386 code, and builds the whole system: libc, every program, and itself. The C library's source is in `/usr/src/libc`. |
| **Userland** (`user/`) | `init`, `login`, `useradd userdel passwd su id whoami chmod chown`, `sh`, `setup mkfs.ext2 mount umount df sync`, `ls cat more echo cp mv rm mkdir rmdir touch wc head tail grep tee seq hexdump stat env which ps kill sleep uname free uptime date clear fetch memtest edit reboot poweroff true false yes`, `cc as ld ar`. |

### Users and logging in
At boot you get a `login:` prompt. Log in as **root**, which has no password
until you set one with `passwd`. Root's home is `/root` (mode 700). Other
users live in `/home/<name>`.

```
useradd alice              # asks for a password (or: useradd -p PASSWORD alice)
su alice                   # become alice; 'exit' to come back
passwd                     # change your own password (root can change anyone's)
userdel -r alice           # delete the account and its home directory
id, whoami, chmod 640 f, chown alice:alice f, ls -l
```

- **Accounts** live in `/etc/passwd`, `/etc/group` and `/etc/shadow`. Shadow is
  root-only. Passwords are stored as salted, iterated SHA-256 hashes.
- **The kernel enforces Unix permissions.** Every file has an owner, a group and
  `rwx` bits. Processes have real and effective uid/gid.
  - Ordinary users can't read `/etc/shadow`, write to `/etc`, enter `/root`,
    signal other users' processes, or reboot.
  - `/tmp` is sticky (1777).
  - `su` and `passwd` are set-user-ID root programs.
- **Accounts survive reboots once the system is installed on a disk** (see below).
  When running live from the CD, they are lost when the VM restarts.

### Disks and persistence
- **At boot,** if the first IDE disk (`/dev/hda`) holds an ext2 filesystem, it
  becomes `/`. Otherwise the system runs live from the CD and says so on the
  console.
- **`setup`** (as root) installs onto the disk. It erases `/dev/hda`, formats it
  with `mkfs.ext2`, copies `/etc`, `/root` and `/home` with their owners and
  permissions, then reboots.
- **On an installed system, `/bin` and `/sbin` still come from the CD,** read-only.
  Booting a newer ISO upgrades every program while your files and accounts stay.
  Put your own programs in `/usr/bin`, which is on `PATH`.
- **`/tmp`, `/dev` and `/proc` are always in memory.** `/tmp` is empty after
  every boot.
- **More disks:** `mkfs.ext2 /dev/hdb`, then `mount /dev/hdb /mnt` (`-r` for
  read-only), and `umount /mnt` when done. `df` shows free space, and `mount`
  with no arguments lists the mounts.
- **The on-disk format is standard ext2:** revision 1 with the filetype,
  sparse_super and large_file features. You can inspect `disk.img` on Linux with
  `e2fsck -fn disk.img` or `debugfs`, or mount it with `-o loop`.

### The shell
- **Syntax:**
  - pipelines `a | b | c`;
  - the redirections `<`, `>` and `>>`;
  - background jobs `&`;
  - command lists `;`, `&&` and `||`;
  - quoting with `'...'`, `"..."` and `\`;
  - `#` comments.
- **Variables:** `NAME=value`, `export`, `unset`, `$NAME`, `${NAME}`, `$?`, `$$`
  and `~`. A prefix assignment such as `FOO=1 cmd` applies to that command only.
  There is no word splitting or globbing.
- **Line editing:**
  - Left and Right arrows, Home and End, Delete and Backspace.
  - ^A, ^E, ^B and ^F move the cursor.
  - ^K, ^U and ^W delete; ^L clears the screen; ^C cancels the line; ^D on an
    empty line exits.
- **History:** Up and Down arrows (or ^P and ^N), `history`, and `!!`, `!N`,
  `!-N` and `!prefix`. It's saved to `~/.sh_history` as each command runs.
- **Tab completion** works for commands (builtins, aliases and `PATH`) and for
  file names. Press Tab twice to list all matches.
- **Startup files:** `/etc/profile`, then `~/.shrc`. The defaults define the
  aliases `ll`, `la` and `..`.
- **Builtins:** `cd` (with `cd -`), `pwd`, `exit`, `logout`, `export`, `unset`,
  `set`, `alias`, `unalias`, `.`/`source`, `type`, `history`, `jobs`, `wait`
  and `help`.
- **Scripts:** run them with `sh file` or `sh -c "cmd"`.

### Writing C programs

The system ships its own C compiler, so you can write and build programs
inside the VM:

```
edit hello.c                      (write a program, ^S save, ^Q quit)
cc -o hello hello.c               (compile and link against /usr/lib/libc.a)
./hello
```

`cc` accepts the usual options: `-c`, `-S`, `-E`, `-o`, `-I`, `-D`, `-U`,
`-L`, `-l`, `-nostdlib` and `-v`. It reads `.c`, `.S` (preprocessed
assembly), `.s`, `.o` and `.a` files. `as`, `ld` and `ar` can also be run on
their own. Headers live in `/usr/include`, and the compiler's own headers
(`stddef.h`, `stdarg.h`, `stdbool.h`, `stdint.h`, `limits.h`) are in
`/usr/lib/cc/include`.

To rebuild the C library from its source inside the VM:

```
mkdir /tmp/lc; cd /tmp/lc
sh /usr/src/libc/build.sh         (leaves crt0.o and libc.a here)
cc -nostdlib -o hello crt0.o ~/hello.c libc.a
```

Limits: no floating point, no `long long`, no inline assembly (put it in a
`.S` file), and no bit-fields. The compiler doesn't optimize, so its programs
are about twice the size of the gcc-built ones. `setup` copies `/usr` to the
disk, so the compiler works the same way on an installed system.

On the host, `make kcc-host` builds the same toolchain for Linux, and
`make test-kcc` rebuilds libc, every program and the compiler itself with it,
then runs the whole test suite on that image.

### Things to try

```
fetch
ls -l /bin
cat /proc/meminfo
seq 1 100 | grep 7 | wc -l
edit /root/notes.txt           (^S save, ^Q quit)
sleep 100                      (then press ^C)
memtest kernel                 (user code can't touch kernel memory)
memtest fork                   (separate address spaces per process)
setup                          (install to the hard disk; then changes persist)
df; mount
seq 1 500 | more
poweroff
```

## Source layout

```
boot/boot.S        CD boot loader (16-bit -> 32-bit)
kernel/
  kernel.h         kernel-wide header (included from every subdirectory)
  main.c           boot entry point and init
  proc.c syscall.c processes, ELF loading, syscall dispatch
  lib.c            kernel string/memory helpers
  arch/            i686 support: entry.S, isr.S, gdt.c, idt.c, linker.ld
  mm/              physical memory and kernel heap
  drivers/         ata (disk), keyboard, tty, console, timer
  fs/              vfs, ext2, initrd.S (the boot initrd is mounted here)
include/kx/abi.h   syscall numbers, structs, errno; shared by kernel and libc
lib/fmt.c          printf formatting shared by kernel and libc
libc/              user-space C library + crt0 + syscall stub + linker script
toolchain/         the C compiler, assembler, linker and ar (one program: /bin/cc)
  cpp.c parse.c gen.c   preprocessor, parser + types, i386 code generator
  as.c ld.c ar.c        assembler, linker, archiver
  include/              the compiler's own headers (stddef.h, stdarg.h, ...)
user/              user programs, grouped by role (basename = program name)
  core/            text and file tools (cat, ls, grep, cp, mv, ...)
  shell/           sh, which, env, clear
  admin/           init, login, su, passwd, useradd, userdel, id, chmod, ...
  disk/            setup, mkfs.ext2, mount, umount, df, sync
  sys/             ps, kill, free, uptime, uname, date, reboot, poweroff, ...
  apps/            edit, fetch, memtest
  devel/           as, ld, ar (front-ends for the toolchain in /bin/cc)
rootfs/            extra files copied into the initrd (/etc, /root, ...)
tools/test.py      automated boot test
```
