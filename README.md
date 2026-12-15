# Kitun-ix

A small Unix-like operating system written from scratch for 32-bit x86 (i686).
The build produces a bootable CD image, `build/kitunix.iso`, meant to be run in
a virtual machine such as QEMU, VirtualBox or VMware, using BIOS/legacy boot.

Nothing third-party runs on the target. The boot loader, kernel, C library,
shell and utilities are all part of this tree.

## Quick start

```
make            # builds build/kitunix.iso
make run        # boots it in QEMU (VGA window + serial console in this terminal)
make test       # headless boot + 61 automated checks (serial console, PS/2 keyboard, users)
```

Requirements on the build host: `gcc` with `-m32` support, GNU `ld`/`as`/`objcopy`,
`genisoimage` (or `mkisofs`), `tar`, `make`, `python3`, and `qemu-system-i386`
for running and testing. The build needs no cross compiler, GRUB or xorriso.

### Tested on
QEMU with TCG and with KVM, from 32 MB to 2 GB of RAM, booting from the ISO
(`-cdrom`) and directly from the kernel (`-kernel build/kernel.elf`).

### VirtualBox / VMware (not tested yet)
Create a VM of type "Other / Other (32-bit)" with at least 32 MB of RAM. Turn
EFI off (legacy BIOS boot), attach `build/kitunix.iso` as the optical drive,
and boot it.

## What's inside

| Layer | What it does |
|---|---|
| **Boot loader** (`boot/boot.S`) | El Torito no-emulation CD boot sector. It enables A20, collects the E820 memory map, and reads the kernel with INT 13h extensions. It copies the kernel above 1 MiB using unreal mode, enters protected mode, and jumps to the kernel with a Multiboot-style info block. The kernel is also Multiboot-compliant, so `qemu -kernel build/kernel.elf` works too. |
| **CPU** | GDT with ring-0 and ring-3 segments and a TSS. IDT with all CPU exceptions, the remapped 8259 PIC, and an `int 0x80` system call gate. |
| **Memory** | A bitmap physical frame allocator fed from the E820 map. Paging gives every process its own page directory. The kernel identity-maps 0–1 GiB with supervisor-only 4 MiB pages, and user space sits at 1–3 GiB with 4 KiB pages. The user stack grows on demand. The kernel heap uses kmalloc/kfree with coalescing. |
| **Processes** | Preemptive round-robin scheduling at 100 Hz. Implements `fork` (full address-space copy), `execve` (ELF32 loader, argv), `exit`, `waitpid`, zombies and reparenting to init, process groups, `kill`, and ignorable signals. Faulting programs are killed with SIGSEGV and don't bring down the system. |
| **Filesystem** | A VFS over a writable RAM filesystem, populated at boot from a ustar initrd linked into the kernel. Has `/dev` (`console`, `tty`, `null`, `zero`, `random`) and `/proc` (`meminfo`, `uptime`, `cpuinfo`, `version`, `mounts`). Supports pipes, `dup`/`dup2`, `rename`, `unlink`, `rmdir` and `lseek`. |
| **Drivers / TTY** | VGA text console with an ANSI escape parser (colors, cursor movement). 16550 serial console, mirrored for both input and output. PS/2 keyboard. CMOS RTC. PIT timer. The TTY has cooked mode with line editing (^C kills the foreground process group, plus ^D and ^U) and a raw mode. ACPI power-off and keyboard-controller reboot. |
| **libc** (`libc/`) | Syscall wrappers, stdio (buffered `FILE`, printf family), malloc on top of `sbrk`, string functions, dirent and time. |
| **Users** | Real and effective uid/gid per process. Owner, group and mode on every file, checked on open, exec, path lookup, create, delete and rename. Supports setuid/setgid programs and the sticky bit. Syscalls: `setuid`, `setgid`, `chmod` and `chown`. The TTY has a no-echo mode for password entry. |
| **Userland** (`user/`) | `init`, `login`, `useradd userdel passwd su id whoami chmod chown`, `sh`, `ls cat echo cp mv rm mkdir rmdir touch wc head tail grep tee seq hexdump stat ps kill sleep uname free uptime date clear fetch memtest edit reboot poweroff true false yes`. |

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
- **Changes don't survive a reboot.** The filesystem lives in RAM, so new users
  and passwords are lost when the VM restarts.

### The shell
Supports pipelines `a | b | c`, the redirections `<`, `>` and `>>`, background
jobs `&`, and command lists `;`, `&&` and `||`. Quoting works with `'...'`,
`"..."` and `\`. It expands `$?`, `$$` and `~`, and skips `#` comments. It can
run scripts (`sh file`, `sh -c "cmd"`). Builtins: `cd pwd exit help jobs wait`.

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
poweroff
```

The filesystem lives in RAM, so changes are lost on reboot.

## Source layout

```
boot/boot.S        CD boot loader (16-bit -> 32-bit)
kernel/            kernel (entry, interrupts, mm, processes, vfs, drivers, syscalls)
include/kx/abi.h   syscall numbers, structs, errno; shared by kernel and libc
lib/fmt.c          printf formatting shared by kernel and libc
libc/              user-space C library + crt0 + linker script
user/              user programs (each .c becomes /bin/<name>; init goes to /sbin)
rootfs/            extra files copied into the initrd (/etc, /root, ...)
tools/test.py      automated boot test
```
