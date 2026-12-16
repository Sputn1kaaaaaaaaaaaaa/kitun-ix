# Kitun-ix build system
#   make        -> build/kitunix.iso
#   make run    -> boot the ISO in QEMU (VGA window + serial console on stdio)
#   make test   -> headless boot + scripted shell session over the serial port
#   make test-kcc -> the same, with libc, every program and cc built by kcc
#   make disk   -> create disk.img (64 MiB, blank) if it doesn't exist yet;
#                  `make run` attaches it - run `setup` inside to install.
#                  It lives outside build/ so `make clean` never erases it.

CC      := gcc
LD      := ld
OBJCOPY := objcopy
GCCINC  := $(shell $(CC) -print-file-name=include)

B := build

COMMON_CFLAGS := -m32 -march=i686 -std=gnu11 -O2 -Wall -Wno-unused-function \
	-ffreestanding -fno-pie -fno-pic -fno-stack-protector -fno-builtin \
	-mgeneral-regs-only -fno-asynchronous-unwind-tables -fcf-protection=none \
	-fno-omit-frame-pointer -nostdinc -isystem $(GCCINC) -Iinclude

KCFLAGS := $(COMMON_CFLAGS) -Ikernel
UCFLAGS := $(COMMON_CFLAGS) -Ilibc/include
ASFLAGS := -m32 -nostdinc -Iinclude

KHEADERS := $(shell find kernel -name '*.h') $(wildcard include/kx/*.h)
KERNEL_C := $(sort $(shell find kernel -name '*.c')) lib/fmt.c
KERNEL_S := kernel/arch/entry.S kernel/arch/isr.S
KOBJS := $(patsubst %.c,$(B)/k/%.o,$(KERNEL_C)) $(patsubst %.S,$(B)/k/%.o,$(KERNEL_S)) $(B)/k/initrd.o

LIBC_C := $(wildcard libc/*.c) lib/fmt.c
LIBC_OBJS := $(patsubst %.c,$(B)/u/%.o,$(LIBC_C)) $(B)/u/libc/syscall.o
CRT0 := $(B)/u/crt0.o
UHEADERS := $(wildcard libc/include/*.h libc/include/sys/*.h include/kx/*.h)

# Userland sources are grouped by role under user/; the program name is the
# file's basename. init is the only program installed in /sbin.
USER_SRCS := $(sort $(shell find user -name '*.c'))
PROGS := $(basename $(notdir $(USER_SRCS)))
ifneq ($(words $(sort $(PROGS))),$(words $(PROGS)))
$(error two user programs share a file name)
endif
SBIN_PROGS := init
BIN_PROGS := $(filter-out $(SBIN_PROGS),$(PROGS))
ROOT := $(B)/root
ROOT_BINS := $(addprefix $(ROOT)/bin/,$(BIN_PROGS)) $(addprefix $(ROOT)/sbin/,$(SBIN_PROGS))
ROOT_FILES := $(shell find rootfs -type f 2>/dev/null)

# The C toolchain (compiler, assembler, linker, ar) is one program, /bin/cc;
# /bin/as, /bin/ld and /bin/ar are small front-ends from user/devel/.
KCC_C := $(sort $(wildcard toolchain/*.c))
KCC_OBJS := $(patsubst %.c,$(B)/u/%.o,$(KCC_C))
KCC_HEADERS := $(wildcard toolchain/include/*.h)
ROOT_BINS += $(ROOT)/bin/cc
# What the compiler needs at run time, installed under /usr
LIBC_SRC := $(wildcard libc/*.c libc/*.S) lib/fmt.c libc/build.sh

ISO := $(B)/kitunix.iso

.PHONY: all iso run run-nographic test test-kcc clean disk kcc-host
all: iso
iso: $(ISO)

# ---------- boot loader ----------
$(B)/boot.bin: boot/boot.S
	@mkdir -p $(dir $@)
	$(CC) -m32 -c $< -o $(B)/boot.o
	$(LD) -m elf_i386 -Ttext=0x7c00 --oformat=binary -e _start -o $@ $(B)/boot.o
	@test $$(stat -c %s $@) -le 2048 || (echo "boot loader too big" && false)
	truncate -s 2048 $@

# ---------- userland ----------
$(B)/u/%.o: %.c $(UHEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

$(B)/u/libc/%.o: libc/%.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -c $< -o $@

$(CRT0): libc/crt0.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -c $< -o $@

$(B)/libc.a: $(LIBC_OBJS)
	@rm -f $@
	ar rcs $@ $^

# One link rule per source file: build/{bin,sbin}/<name> from build/u/user/<dir>/<name>.o
define USER_PROG_RULE
$(B)/$(2)/$(1): $(B)/u/$(3).o $(CRT0) $(B)/libc.a libc/user.ld
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_i386 -T libc/user.ld -s -o $$@ $$(CRT0) $$< $(B)/libc.a
endef
define USER_PROG_DISPATCH
$(eval $(call USER_PROG_RULE,$(1),$(if $(filter $(1),$(SBIN_PROGS)),sbin,bin),$(2)))
endef
$(foreach s,$(USER_SRCS),$(call USER_PROG_DISPATCH,$(strip $(basename $(notdir $(s)))),$(strip $(basename $(s)))))

# ---------- C toolchain ----------
$(KCC_OBJS): toolchain/cc.h
$(B)/u/user/devel/%.o: user/devel/tool.h

$(B)/bin/cc: $(KCC_OBJS) $(CRT0) $(B)/libc.a libc/user.ld
	@mkdir -p $(dir $@)
	$(LD) -m elf_i386 -T libc/user.ld -s -o $@ $(CRT0) $(KCC_OBJS) $(B)/libc.a

# The same toolchain built for the host (Linux), for development:
#   make kcc-host && build/host/kcc -nostdinc -Itoolchain/include -Ilibc/include -Iinclude -S x.c
kcc-host: $(B)/host/kcc
$(B)/host/kcc: $(KCC_C) toolchain/cc.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wno-unused-function -o $@ $(KCC_C)

$(ROOT)/bin/%: $(B)/bin/%
	@mkdir -p $(dir $@)
	cp $< $@

$(ROOT)/sbin/%: $(B)/sbin/%
	@mkdir -p $(dir $@)
	cp $< $@

$(B)/initrd.tar: $(ROOT_BINS) $(ROOT_FILES) $(UHEADERS) $(KCC_HEADERS) $(LIBC_SRC) $(B)/libc.a $(CRT0)
	@mkdir -p $(ROOT)
	cp -r rootfs/. $(ROOT)/
	mkdir -p $(ROOT)/home
	mkdir -p $(ROOT)/usr/bin $(ROOT)/usr/include/sys $(ROOT)/usr/include/kx $(ROOT)/usr/lib/cc/include $(ROOT)/usr/src/libc
	cp libc/include/*.h $(ROOT)/usr/include/
	cp libc/include/sys/*.h $(ROOT)/usr/include/sys/
	cp include/kx/*.h $(ROOT)/usr/include/kx/
	cp $(KCC_HEADERS) $(ROOT)/usr/lib/cc/include/
	cp $(B)/libc.a $(ROOT)/usr/lib/libc.a
	cp $(CRT0) $(ROOT)/usr/lib/crt0.o
	cp $(LIBC_SRC) $(ROOT)/usr/src/libc/
	chmod -R go-w $(ROOT)
	chmod 600 $(ROOT)/etc/shadow
	chmod 700 $(ROOT)/root
	chmod 4755 $(ROOT)/bin/su $(ROOT)/bin/passwd
	tar --format=ustar --owner=0 --group=0 -cf $@ -C $(ROOT) .

# ---------- kernel ----------
$(B)/k/%.o: %.c $(KHEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -c $< -o $@

$(B)/k/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -c $< -o $@

$(B)/k/initrd.o: kernel/fs/initrd.S $(B)/initrd.tar
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -DINITRD_PATH='"$(B)/initrd.tar"' -c $< -o $@

$(B)/kernel.elf: $(KOBJS) kernel/arch/linker.ld
	$(LD) -m elf_i386 --no-warn-rwx-segments -T kernel/arch/linker.ld -o $@ $(KOBJS)

$(B)/kernel.bin: $(B)/kernel.elf
	$(OBJCOPY) -O binary $< $@

# ---------- ISO ----------
$(ISO): $(B)/boot.bin $(B)/kernel.bin README.md
	@mkdir -p $(B)/iso/boot
	cat $(B)/boot.bin $(B)/kernel.bin > $(B)/iso/boot/boot.img
	cp README.md $(B)/iso/README.TXT
	genisoimage -quiet -V KITUNIX -R -J -c boot/boot.cat -b boot/boot.img \
		-no-emul-boot -boot-load-size 4 -boot-info-table -o $@ $(B)/iso
	@echo "==> $@ ready ($$(du -h $@ | cut -f1))"

QEMU := qemu-system-i386
DISK := disk.img
DISK_SIZE := 64M
QEMU_FLAGS := -m 128M -cdrom $(ISO) -boot d \
	-drive file=$(DISK),format=raw,if=ide,index=0,media=disk

disk: $(DISK)
$(DISK):
	truncate -s $(DISK_SIZE) $@
	@echo "==> $@: blank $(DISK_SIZE) disk. Boot with 'make run', log in as root and run 'setup'."

run: $(ISO) $(DISK)
	$(QEMU) $(QEMU_FLAGS) -serial stdio

run-nographic: $(ISO) $(DISK)
	$(QEMU) $(QEMU_FLAGS) -display none -serial stdio

test: $(ISO)
	python3 tools/test.py $(ISO)

# Rebuild libc, all programs and the compiler itself with kcc (in build-kcc/)
# and run the whole test suite on that image.
test-kcc: $(B)/host/kcc
	rm -rf build-kcc
	$(MAKE) B=build-kcc iso
	sh tools/kcc-userland.sh $(B)/host/kcc build-kcc
	$(MAKE) B=build-kcc iso
	python3 tools/test.py build-kcc/kitunix.iso

clean:
	rm -rf build build-kcc
