/* ATA (IDE) PIO disk driver with a write-through sector cache.
 *
 * Probes the four legacy positions (primary/secondary x master/slave),
 * skipping ATAPI drives such as the CD-ROM. Transfers are polled; while
 * polling inside a system call interrupts are enabled so the timer and the
 * keyboard keep working (the timer only preempts user mode or idle, so no
 * other process can run in the middle of a disk operation).
 */
#include "kernel.h"

#define ATA_TIMEOUT 2000000

typedef struct {
    int present;
    uint16_t io, ctrl;
    int slave;
    uint32_t sectors;
    char model[41];
} ata_dev_t;

static ata_dev_t devs[4] = {
    { 0, 0x1F0, 0x3F6, 0, 0, "" }, { 0, 0x1F0, 0x3F6, 1, 0, "" },
    { 0, 0x170, 0x376, 0, 0, "" }, { 0, 0x170, 0x376, 1, 0, "" },
};

static void delay400(ata_dev_t *d) { for (int i = 0; i < 4; i++) inb(d->ctrl); }

static int irq_ok(void) { return current && current != &procs[0]; }

/* Wait for BSY to clear; optionally for DRQ. Returns 0 or -EIO. */
static int ata_wait(ata_dev_t *d, int want_drq)
{
    int en = irq_ok();
    if (en) sti();
    int r = -EIO;
    for (int i = 0; i < ATA_TIMEOUT; i++) {
        uint8_t s = inb(d->io + 7);
        if (s == 0xFF) break;
        if (s & 0x80) continue;                 /* BSY */
        if (s & 0x21) break;                    /* ERR / DF */
        if (!want_drq || (s & 0x08)) { r = 0; break; }
    }
    if (en) cli();
    return r;
}

static void ata_select(ata_dev_t *d, uint32_t lba)
{
    outb(d->io + 6, 0xE0 | (d->slave << 4) | ((lba >> 24) & 0x0F));
    delay400(d);
}

static void identify(int n)
{
    ata_dev_t *d = &devs[n];
    outb(d->ctrl, 0x02);                        /* nIEN: no interrupts */
    outb(d->io + 6, 0xA0 | (d->slave << 4));
    delay400(d);
    outb(d->io + 2, 0); outb(d->io + 3, 0); outb(d->io + 4, 0); outb(d->io + 5, 0);
    outb(d->io + 7, 0xEC);                      /* IDENTIFY */
    uint8_t s = inb(d->io + 7);
    if (s == 0 || s == 0xFF) return;
    for (int i = 0; i < ATA_TIMEOUT && (inb(d->io + 7) & 0x80); i++) ;
    if (inb(d->io + 4) || inb(d->io + 5)) return;   /* ATAPI / SATA signature */
    if (ata_wait(d, 1) < 0) return;
    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(d->io);
    uint32_t sectors = id[60] | (uint32_t)id[61] << 16;
    if (!sectors) return;
    if (sectors > 0x3FFFFF) sectors = 0x3FFFFF;     /* cap just under 2 GiB (32-bit offsets) */
    for (int i = 0; i < 20; i++) { d->model[2*i] = id[27 + i] >> 8; d->model[2*i+1] = id[27 + i] & 0xFF; }
    d->model[40] = 0;
    for (int i = 39; i >= 0 && d->model[i] == ' '; i--) d->model[i] = 0;
    d->sectors = sectors;
    d->present = 1;
}

static int ata_rw(int n, uint32_t lba, void *buf, int write)
{
    ata_dev_t *d = &devs[n];
    if (!d->present || lba >= d->sectors) return -EIO;
    ata_select(d, lba);
    outb(d->io + 2, 1);
    outb(d->io + 3, lba & 0xFF);
    outb(d->io + 4, (lba >> 8) & 0xFF);
    outb(d->io + 5, (lba >> 16) & 0xFF);
    outb(d->io + 7, write ? 0x30 : 0x20);
    if (ata_wait(d, 1) < 0) return -EIO;
    uint16_t *w = buf;
    if (write) {
        for (int i = 0; i < 256; i++) outw(d->io, w[i]);
        if (ata_wait(d, 0) < 0) return -EIO;
    } else {
        for (int i = 0; i < 256; i++) w[i] = inw(d->io);
    }
    return 0;
}

void ata_flush(void)
{
    for (int n = 0; n < 4; n++) {
        ata_dev_t *d = &devs[n];
        if (!d->present) continue;
        ata_select(d, 0);
        outb(d->io + 7, 0xE7);                  /* CACHE FLUSH */
        ata_wait(d, 0);
    }
}

/* ---------- sector cache (write-through, direct-mapped by hash) ---------- */

static uint32_t CACHE_SLOTS = 4096;             /* 2 MiB; less on small machines */

typedef struct { int dev; uint32_t lba; int valid; uint8_t data[512]; } cslot_t;
static cslot_t *cache;

static cslot_t *slot_for(int dev, uint32_t lba)
{
    return &cache[(lba * 2654435761u + (uint32_t)dev * 40503u) % CACHE_SLOTS];
}

int disk_read_sector(int dev, uint32_t lba, void *buf)
{
    cslot_t *s = slot_for(dev, lba);
    if (s->valid && s->dev == dev && s->lba == lba) { memcpy(buf, s->data, 512); return 0; }
    int r = ata_rw(dev, lba, s->data, 0);
    if (r < 0) { s->valid = 0; return r; }
    s->dev = dev; s->lba = lba; s->valid = 1;
    memcpy(buf, s->data, 512);
    return 0;
}

int disk_write_sector(int dev, uint32_t lba, const void *buf)
{
    cslot_t *s = slot_for(dev, lba);
    memcpy(s->data, buf, 512);
    s->dev = dev; s->lba = lba; s->valid = 1;
    int r = ata_rw(dev, lba, s->data, 1);
    if (r < 0) s->valid = 0;
    return r;
}

/* Byte-granular access used by /dev/hdX and the filesystem. */
int disk_read(int dev, uint32_t off, void *buf, uint32_t n)
{
    uint8_t sec[512];
    uint8_t *p = buf;
    uint32_t done = 0;
    while (done < n) {
        uint32_t lba = (off + done) >> 9, so = (off + done) & 511;
        uint32_t chunk = 512 - so;
        if (chunk > n - done) chunk = n - done;
        if (so == 0 && chunk == 512) {
            if (disk_read_sector(dev, lba, p + done) < 0) return done ? (int)done : -EIO;
        } else {
            if (disk_read_sector(dev, lba, sec) < 0) return done ? (int)done : -EIO;
            memcpy(p + done, sec + so, chunk);
        }
        done += chunk;
    }
    return (int)done;
}

int disk_write(int dev, uint32_t off, const void *buf, uint32_t n)
{
    uint8_t sec[512];
    const uint8_t *p = buf;
    uint32_t done = 0;
    while (done < n) {
        uint32_t lba = (off + done) >> 9, so = (off + done) & 511;
        uint32_t chunk = 512 - so;
        if (chunk > n - done) chunk = n - done;
        if (so == 0 && chunk == 512) {
            if (disk_write_sector(dev, lba, p + done) < 0) return done ? (int)done : -EIO;
        } else {
            if (disk_read_sector(dev, lba, sec) < 0) return done ? (int)done : -EIO;
            memcpy(sec + so, p + done, chunk);
            if (disk_write_sector(dev, lba, sec) < 0) return done ? (int)done : -EIO;
        }
        done += chunk;
    }
    return (int)done;
}

uint32_t disk_size(int dev) { return dev >= 0 && dev < 4 && devs[dev].present ? devs[dev].sectors * 512 : 0; }
int disk_present(int dev) { return dev >= 0 && dev < 4 && devs[dev].present; }
const char *disk_model(int dev) { return devs[dev].model; }

void ata_init(void)
{
    if (heap_total() < (16u << 20)) CACHE_SLOTS = 512;
    cache = kzalloc(sizeof(cslot_t) * CACHE_SLOTS);
    if (!cache) panic("ata: no memory for disk cache");
    for (int n = 0; n < 4; n++) {
        if (inb(devs[n].io + 7) == 0xFF) continue;   /* floating bus */
        identify(n);
        if (devs[n].present)
            kprintf("ata: hd%c: %s, %u MiB\n", 'a' + n, devs[n].model, devs[n].sectors / 2048);
    }
}
