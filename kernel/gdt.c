#include "kernel.h"

struct gdt_entry {
    uint16_t limit_low, base_low;
    uint8_t base_mid, access, gran, base_high;
} __attribute__((packed));

struct gdtr { uint16_t limit; uint32_t base; } __attribute__((packed));

struct tss {
    uint32_t prev, esp0, ss0, esp1, ss1, esp2, ss2, cr3, eip, eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs, ldt;
    uint16_t trap, iomap;
} __attribute__((packed));

static struct gdt_entry gdt[6];
static struct gdtr gdtr;
static struct tss tss;

extern void gdt_flush(void *);

static void set(int i, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran)
{
    gdt[i].base_low = base & 0xFFFF;
    gdt[i].base_mid = (base >> 16) & 0xFF;
    gdt[i].base_high = (base >> 24) & 0xFF;
    gdt[i].limit_low = limit & 0xFFFF;
    gdt[i].gran = (uint8_t)(((limit >> 16) & 0x0F) | (gran & 0xF0));
    gdt[i].access = access;
}

void gdt_init(void)
{
    set(0, 0, 0, 0, 0);
    set(1, 0, 0xFFFFF, 0x9A, 0xC0);   /* 0x08 kernel code */
    set(2, 0, 0xFFFFF, 0x92, 0xC0);   /* 0x10 kernel data */
    set(3, 0, 0xFFFFF, 0xFA, 0xC0);   /* 0x1B user code */
    set(4, 0, 0xFFFFF, 0xF2, 0xC0);   /* 0x23 user data */
    memset(&tss, 0, sizeof tss);
    tss.ss0 = 0x10;
    tss.iomap = sizeof tss;
    set(5, (uint32_t)&tss, sizeof tss - 1, 0x89, 0x00);  /* 0x28 TSS */
    gdtr.limit = sizeof gdt - 1;
    gdtr.base = (uint32_t)gdt;
    gdt_flush(&gdtr);
}

void tss_set_esp0(uint32_t esp0) { tss.esp0 = esp0; }
