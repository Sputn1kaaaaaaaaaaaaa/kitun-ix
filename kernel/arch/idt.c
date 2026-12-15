/* IDT, 8259 PIC, exception handling and the central interrupt dispatcher. */
#include "kernel.h"

struct idt_entry {
    uint16_t off_low, sel;
    uint8_t zero, flags;
    uint16_t off_high;
} __attribute__((packed));

struct idtr { uint16_t limit; uint32_t base; } __attribute__((packed));

static struct idt_entry idt[256];
static struct idtr idtr;
static irq_handler_t irq_handlers[16];

extern uint32_t isr_table[48];
extern uint32_t isr_syscall;

static const char *exc_names[32] = {
    "Divide error", "Debug", "NMI", "Breakpoint", "Overflow", "Bound range",
    "Invalid opcode", "Device not available", "Double fault", "Coprocessor overrun",
    "Invalid TSS", "Segment not present", "Stack fault", "General protection fault",
    "Page fault", "Reserved", "x87 FPU error", "Alignment check", "Machine check",
    "SIMD FP exception", "Virtualization", "Control protection", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Hypervisor injection",
    "VMM communication", "Security", "Reserved"
};

static void set_gate(int n, uint32_t handler, uint8_t flags)
{
    idt[n].off_low = handler & 0xFFFF;
    idt[n].off_high = handler >> 16;
    idt[n].sel = 0x08;
    idt[n].zero = 0;
    idt[n].flags = flags;
}

static void pic_remap(void)
{
    outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait(); outb(0xA1, 0x28); io_wait();
    outb(0x21, 0x04); io_wait(); outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait(); outb(0xA1, 0x01); io_wait();
    outb(0x21, 0xFF); outb(0xA1, 0xFF);   /* mask all until installed */
}

static void pic_unmask(int irq)
{
    if (irq < 8) outb(0x21, inb(0x21) & ~(1 << irq));
    else {
        outb(0xA1, inb(0xA1) & ~(1 << (irq - 8)));
        outb(0x21, inb(0x21) & ~(1 << 2));
    }
}

void irq_install(int irq, irq_handler_t h)
{
    irq_handlers[irq] = h;
    pic_unmask(irq);
}

void idt_init(void)
{
    pic_remap();
    for (int i = 0; i < 48; i++) set_gate(i, isr_table[i], 0x8E);
    set_gate(0x80, isr_syscall, 0xEE);   /* DPL 3: callable from user mode */
    idtr.limit = sizeof idt - 1;
    idtr.base = (uint32_t)idt;
    __asm__ volatile("lidt %0" :: "m"(idtr));
}

static void dump_regs(regs_t *r)
{
    kprintf("  eip=%08x cs=%04x eflags=%08x err=%08x\n", r->eip, r->cs, r->eflags, r->err_code);
    kprintf("  eax=%08x ebx=%08x ecx=%08x edx=%08x\n", r->eax, r->ebx, r->ecx, r->edx);
    kprintf("  esi=%08x edi=%08x ebp=%08x cr2=%08x\n", r->esi, r->edi, r->ebp, read_cr2());
}

static void exception(regs_t *r)
{
    int user = (r->cs & 3) == 3;
    if (r->int_no == 14) {
        uint32_t addr = read_cr2();
        /* Grow the user stack on demand (also when the kernel touches it). */
        if (!(r->err_code & 1) && stack_grow(addr))
            return;
        if (user) {
            kprintf("\033[1;31m%s[%d]: segmentation fault at 0x%08x (eip 0x%08x)\033[0m\n",
                    current->name, current->pid, addr, r->eip);
            current->killed = SIGSEGV;
            return;
        }
        kprintf("\nPage fault at 0x%08x (%s, %s) in kernel, pid %d\n", addr,
                r->err_code & 1 ? "protection" : "not present",
                r->err_code & 2 ? "write" : "read", current ? current->pid : -1);
        dump_regs(r);
        panic("unhandled kernel page fault");
    }
    if (user) {
        int sig = SIGSEGV;
        if (r->int_no == 0) sig = SIGFPE;
        else if (r->int_no == 6) sig = SIGILL;
        kprintf("\033[1;31m%s[%d]: %s (eip 0x%08x)\033[0m\n", current->name, current->pid,
                exc_names[r->int_no], r->eip);
        current->killed = sig;
        return;
    }
    kprintf("\nException %u: %s\n", r->int_no, exc_names[r->int_no & 31]);
    dump_regs(r);
    panic("unhandled CPU exception in kernel mode");
}

void isr_handler(regs_t *r)
{
    if (r->int_no == 0x80) {
        current->tf = r;
        syscall_dispatch(r);
    } else if (r->int_no >= 32 && r->int_no < 48) {
        int irq = r->int_no - 32;
        if (irq == 7 || irq == 15) {            /* spurious? */
            outb(irq == 7 ? 0x20 : 0xA0, 0x0B);
            uint8_t isr = inb(irq == 7 ? 0x20 : 0xA0);
            if (!(isr & 0x80)) { if (irq == 15) outb(0x20, 0x20); return; }
        }
        if (irq >= 8) outb(0xA0, 0x20);
        outb(0x20, 0x20);
        if (irq_handlers[irq]) irq_handlers[irq](r);
    } else {
        exception(r);
    }

    /* Deliver pending fatal signals on the way back to user mode. */
    if ((r->cs & 3) == 3 && current->killed)
        do_exit(current->killed & 0x7f);
}
