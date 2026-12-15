/* PIT timer (preemption + sleeping) and CMOS real-time clock. */
#include "kernel.h"

volatile uint32_t ticks;
uint32_t boot_epoch;

static void timer_irq(regs_t *r)
{
    ticks++;
    if (current) current->cpu_ticks++;
    wakeup((void *)&ticks);
    /* Preempt user code (and the idle loop) every tick. */
    if ((r->cs & 3) == 3 || current == &procs[0])
        schedule();
}

void timer_init(void)
{
    uint32_t div = 1193182 / HZ;
    outb(0x43, 0x36);
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);
    irq_install(0, timer_irq);
    boot_epoch = rtc_time();
}

static uint8_t cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }

static int bcd(int v) { return (v & 0x0F) + (v >> 4) * 10; }

static uint32_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint32_t)(era * 146097 + (int)doe - 719468);
}

uint32_t rtc_time(void)
{
    while (cmos(0x0A) & 0x80) ;   /* wait for update to finish */
    int sec = cmos(0x00), min = cmos(0x02), hour = cmos(0x04);
    int day = cmos(0x07), mon = cmos(0x08), year = cmos(0x09);
    int century = cmos(0x32);
    uint8_t b = cmos(0x0B);
    if (!(b & 0x04)) {
        sec = bcd(sec); min = bcd(min); hour = bcd(hour & 0x7F) | (hour & 0x80);
        day = bcd(day); mon = bcd(mon); year = bcd(year); century = bcd(century);
    }
    if (!(b & 0x02) && (hour & 0x80)) hour = ((hour & 0x7F) + 12) % 24;
    hour &= 0x7F;
    int fullyear = (century >= 19 && century <= 30 ? century : 20) * 100 + year;
    return days_from_civil(fullyear, mon, day) * 86400u + hour * 3600 + min * 60 + sec;
}

uint32_t now_epoch(void) { return boot_epoch + ticks / HZ; }
