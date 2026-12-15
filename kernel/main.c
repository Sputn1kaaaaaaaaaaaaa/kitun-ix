/* Kitun-ix kernel entry point. */
#include "kernel.h"

extern uint8_t __kernel_end[];
extern const uint8_t initrd_start[], initrd_end[];

void cpu_brand(char *out, int n)
{
    uint32_t r[12];
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000));
    if (a < 0x80000004) {
        __asm__ volatile("cpuid" : "=a"(a), "=b"(r[0]), "=c"(r[2]), "=d"(r[1]) : "a"(0));
        r[3] = 0;
        strlcpy(out, (char *)r, n);
        return;
    }
    for (uint32_t i = 0; i < 3; i++)
        __asm__ volatile("cpuid" : "=a"(r[i*4]), "=b"(r[i*4+1]), "=c"(r[i*4+2]), "=d"(r[i*4+3])
                         : "a"(0x80000002 + i));
    char tmp[49];
    memcpy(tmp, r, 48);
    tmp[48] = 0;
    char *s = tmp;
    while (*s == ' ') s++;
    strlcpy(out, s, n);
}

void sys_reboot(int cmd)
{
    ata_flush();
    cli();
    if (cmd == RB_POWEROFF) {
        kprintf("Powering off...\n");
        outw(0x604, 0x2000);    /* QEMU (ACPI PM1a) */
        outw(0xB004, 0x2000);   /* Bochs / old QEMU */
        outw(0x4004, 0x3400);   /* VirtualBox */
        kprintf("Power off failed; it is now safe to turn off your computer.\n");
        for (;;) __asm__ volatile("hlt");
    }
    kprintf("Rebooting...\n");
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) ;
    outb(0x64, 0xFE);
    /* fall back to a triple fault */
    struct { uint16_t l; uint32_t b; } __attribute__((packed)) z = { 0, 0 };
    __asm__ volatile("lidt %0; int $3" :: "m"(z));
    for (;;) __asm__ volatile("hlt");
}

void kmain(uint32_t magic, mb_info_t *mb)
{
    serial_init();
    console_init();
    kprintf("\033[1;36mKitun-ix\033[0m %s (%s) starting\n", KX_RELEASE, KX_MACHINE);
    if (magic != 0x2BADB002) { kprintf("warning: bad boot magic %x\n", magic); mb = NULL; }

    gdt_init();
    idt_init();

    /* Memory: kernel image, then the kernel heap, then free frames. */
    uint32_t kend = ((uint32_t)__kernel_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    uint32_t mem_kb = mb && (mb->flags & 1) ? mb->mem_upper + 1024 : 32 * 1024;
    uint32_t heap_size = mem_kb >= 256 * 1024 ? 32u << 20 : mem_kb >= 64 * 1024 ? 16u << 20 : 4u << 20;
    pmm_init(mb, kend + heap_size);
    heap_init(kend, heap_size);
    paging_init();
    kprintf("mem: %u KiB usable, %u KiB heap, kernel ends at 0x%x\n",
            pmm_total_kb(), heap_size / 1024, kend);

    sched_init();
    timer_init();
    keyboard_init();
    irq_install(4, (irq_handler_t)serial_irq);

    ata_init();
    vfs_init();
    initrd_load(initrd_start, (uint32_t)(initrd_end - initrd_start));
    vfs_mount_disk_root();

    char brand[64];
    cpu_brand(brand, sizeof brand);
    kprintf("cpu: %s\n", brand);

    int pid = proc_spawn_init("/sbin/init");
    if (pid < 0) panic("cannot start /sbin/init (error %d)", pid);
    kprintf("Starting /sbin/init (pid %d)\n\n", pid);
    idle_loop();
}
