# Kitun-ix build system
#   make        -> build/kitunix.iso
#   make run    -> boot the ISO in QEMU (VGA window + serial console on stdio)
#   make test   -> headless boot + scripted shell session over the serial port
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
LIBC_OBJS := $(patsubst %.c,$(B)/u/%.o,$(LIBC_C))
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

ISO := $(B)/kitunix.iso

.PHONY: all iso run run-nographic test clean disk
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

$(ROOT)/bin/%: $(B)/bin/%
	@mkdir -p $(dir $@)
	cp $< $@

$(ROOT)/sbin/%: $(B)/sbin/%
	@mkdir -p $(dir $@)
	cp $< $@

$(B)/initrd.tar: $(ROOT_BINS) $(ROOT_FILES)
	@mkdir -p $(ROOT)
	cp -r rootfs/. $(ROOT)/
	mkdir -p $(ROOT)/home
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

clean:
	rm -rf build
