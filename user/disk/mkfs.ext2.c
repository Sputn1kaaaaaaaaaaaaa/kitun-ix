/* mkfs.ext2 - create an ext2 filesystem on a block device or image file.
 *
 * Produces a revision 1 filesystem with the filetype, sparse_super and
 * large_file features, 128-byte inodes, one inode per 4 KiB of space, and
 * the root directory plus lost+found - the layout e2fsck expects.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>

static int fd;
static unsigned bs, log_bs;

static void put32(unsigned char *p, unsigned v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(unsigned char *p, unsigned v) { p[0] = v; p[1] = v >> 8; }

static void wr(unsigned off, const void *buf, unsigned n)
{
    if (lseek(fd, (int)off, SEEK_SET) < 0 || write(fd, buf, n) != (int)n) {
        fprintf(stderr, "mkfs.ext2: write at %u: %s\n", off, strerror(errno));
        exit(1);
    }
}

static void wblock(unsigned b, const void *buf) { wr(b << log_bs, buf, bs); }

static int is_pow(unsigned g, unsigned base)
{
    while (g > 1 && g % base == 0) g /= base;
    return g == 1;
}

/* sparse_super: superblock backups only in groups 0, 1 and powers of 3, 5, 7 */
static int has_super(unsigned g) { return g <= 1 || is_pow(g, 3) || is_pow(g, 5) || is_pow(g, 7); }

int main(int argc, char **argv)
{
    int quiet = 0;
    const char *dev = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-q")) quiet = 1;
        else dev = argv[i];
    }
    if (!dev) { fprintf(stderr, "usage: mkfs.ext2 [-q] DEVICE\n"); return 1; }
    fd = open(dev, O_RDWR);
    if (fd < 0) { fprintf(stderr, "mkfs.ext2: %s: %s\n", dev, strerror(errno)); return 1; }
    int end = lseek(fd, 0, SEEK_END);
    if (end < 0) { fprintf(stderr, "mkfs.ext2: %s: cannot get size\n", dev); return 1; }
    unsigned size = (unsigned)end;
    if (size < 1024 * 1024) { fprintf(stderr, "mkfs.ext2: %s: too small (%u bytes)\n", dev, size); return 1; }

    log_bs = size >= 512u * 1024 * 1024 ? 12 : 10;
    bs = 1u << log_bs;
    unsigned fdb = bs == 1024 ? 1 : 0;
    unsigned bpg = bs * 8;
    unsigned blocks = size >> log_bs;
    unsigned ngroups = (blocks - fdb + bpg - 1) / bpg;
    unsigned inodes_per_block = bs / 128;
    unsigned total_inodes_want = size / 4096;
    unsigned ipg = (total_inodes_want + ngroups - 1) / ngroups;
    ipg = (ipg + inodes_per_block - 1) / inodes_per_block * inodes_per_block;
    if (ipg < 16) ipg = 16;
    if (ipg > bs * 8) ipg = bs * 8;
    unsigned itb = ipg / inodes_per_block;      /* inode table blocks per group */
    unsigned gdt_blocks = (ngroups * 32 + bs - 1) / bs;

    /* drop a last group too small to hold its own metadata */
    unsigned last = blocks - fdb - (ngroups - 1) * bpg;
    unsigned last_overhead = (has_super(ngroups - 1) ? 1 + gdt_blocks : 0) + 2 + itb;
    if (ngroups > 1 && last < last_overhead + 50) {
        ngroups--;
        blocks = fdb + ngroups * bpg;
        gdt_blocks = (ngroups * 32 + bs - 1) / bs;
    }
    unsigned inodes = ipg * ngroups;

    unsigned char *buf = malloc(bs), *gdt = calloc(gdt_blocks, bs), *bm = malloc(bs);
    unsigned char sb[1024];
    if (!buf || !gdt || !bm) { fprintf(stderr, "mkfs.ext2: out of memory\n"); return 1; }

    if (!quiet)
        printf("Creating ext2 filesystem on %s: %u blocks of %u bytes, %u inodes, %u group%s\n",
               dev, blocks, bs, inodes, ngroups, ngroups == 1 ? "" : "s");

    unsigned now = (unsigned)time(NULL);
    unsigned free_blocks = 0, root_block = 0, lf_block = 0;

    /* per-group metadata and bitmaps */
    for (unsigned g = 0; g < ngroups; g++) {
        unsigned start = fdb + g * bpg;
        unsigned nblk = g == ngroups - 1 ? blocks - start : bpg;
        unsigned meta = has_super(g) ? 1 + gdt_blocks : 0;
        unsigned bb = start + meta, ib = bb + 1, it = ib + 1;
        unsigned used = meta + 2 + itb;
        unsigned dirs = 0, ifree = ipg;
        if (g == 0) {
            root_block = start + used;
            lf_block = start + used + 1;
            used += 2;
            dirs = 2;
            ifree -= 11;            /* inodes 1-10 reserved, 11 = lost+found */
        }
        /* block bitmap: metadata used, padding past the group's end set */
        memset(bm, 0, bs);
        for (unsigned i = 0; i < used; i++) bm[i >> 3] |= 1 << (i & 7);
        for (unsigned i = nblk; i < bs * 8; i++) bm[i >> 3] |= 1 << (i & 7);
        wblock(bb, bm);
        /* inode bitmap */
        memset(bm, 0, bs);
        if (g == 0) for (unsigned i = 0; i < 11; i++) bm[i >> 3] |= 1 << (i & 7);
        for (unsigned i = ipg; i < bs * 8; i++) bm[i >> 3] |= 1 << (i & 7);
        wblock(ib, bm);
        /* inode table */
        memset(buf, 0, bs);
        for (unsigned i = 0; i < itb; i++) wblock(it + i, buf);

        unsigned char *d = gdt + g * 32;
        put32(d + 0, bb);
        put32(d + 4, ib);
        put32(d + 8, it);
        put16(d + 12, nblk - used);
        put16(d + 14, ifree);
        put16(d + 16, dirs);
        free_blocks += nblk - used;
    }

    /* superblock */
    memset(sb, 0, sizeof sb);
    put32(sb + 0, inodes);
    put32(sb + 4, blocks);
    put32(sb + 8, blocks / 20);             /* 5% reserved for root */
    put32(sb + 12, free_blocks);
    put32(sb + 16, inodes - 11);
    put32(sb + 20, fdb);
    put32(sb + 24, log_bs - 10);
    put32(sb + 28, log_bs - 10);
    put32(sb + 32, bpg);
    put32(sb + 36, bpg);
    put32(sb + 40, ipg);
    put32(sb + 48, now);                    /* wtime */
    put16(sb + 54, 0xFFFF);                 /* max mount count: no forced checks */
    put16(sb + 56, 0xEF53);
    put16(sb + 58, 1);                      /* clean */
    put16(sb + 60, 1);                      /* errors: continue */
    put32(sb + 64, now);                    /* lastcheck */
    put32(sb + 76, 1);                      /* revision 1 */
    put32(sb + 84, 11);                     /* first non-reserved inode */
    put16(sb + 88, 128);                    /* inode size */
    put32(sb + 96, 0x0002);                 /* incompat: filetype */
    put32(sb + 100, 0x0001 | 0x0002);       /* ro_compat: sparse_super, large_file */
    int rnd = open("/dev/random", O_RDONLY);
    if (rnd >= 0) { read(rnd, sb + 104, 16); close(rnd); }
    sb[104 + 6] = (sb[104 + 6] & 0x0F) | 0x40;   /* UUID version 4 */
    sb[104 + 8] = (sb[104 + 8] & 0x3F) | 0x80;
    strcpy((char *)sb + 120, "kitunix");    /* volume name */

    for (unsigned g = 0; g < ngroups; g++) {
        if (!has_super(g)) continue;
        unsigned start = fdb + g * bpg;
        put16(sb + 90, g);                  /* block group number of this copy */
        if (g == 0) wr(1024, sb, 1024);
        else {
            memset(buf, 0, bs);
            memcpy(buf, sb, 1024);
            wblock(start, buf);
        }
        for (unsigned i = 0; i < gdt_blocks; i++) wblock(start + 1 + i, gdt + i * bs);
    }
    if (fdb == 0) { /* 4 KiB blocks: block 0 holds the boot sector area + superblock */ }

    /* inodes: 2 = root, 11 = lost+found */
    unsigned char ino[128];
    unsigned it0 = fdb + (has_super(0) ? 1 + gdt_blocks : 0) + 2;
    memset(ino, 0, sizeof ino);
    put16(ino + 0, 0x4000 | 0755);
    put32(ino + 4, bs);
    put32(ino + 8, now); put32(ino + 12, now); put32(ino + 16, now);
    put16(ino + 26, 3);                     /* ., .., lost+found/.. */
    put32(ino + 28, bs / 512);
    put32(ino + 40, root_block);
    wr((it0 << log_bs) + 1 * 128, ino, 128);
    put16(ino + 0, 0x4000 | 0700);
    put16(ino + 26, 2);
    put32(ino + 40, lf_block);
    wr((it0 << log_bs) + 10 * 128, ino, 128);

    /* directory blocks */
    memset(buf, 0, bs);
    put32(buf + 0, 2);  put16(buf + 4, 12); buf[6] = 1; buf[7] = 2; buf[8] = '.';
    put32(buf + 12, 2); put16(buf + 16, 12); buf[18] = 2; buf[19] = 2; buf[20] = '.'; buf[21] = '.';
    put32(buf + 24, 11); put16(buf + 28, bs - 24); buf[30] = 10; buf[31] = 2;
    memcpy(buf + 32, "lost+found", 10);
    wblock(root_block, buf);
    memset(buf, 0, bs);
    put32(buf + 0, 11); put16(buf + 4, 12); buf[6] = 1; buf[7] = 2; buf[8] = '.';
    put32(buf + 12, 2); put16(buf + 16, bs - 12); buf[18] = 2; buf[19] = 2; buf[20] = '.'; buf[21] = '.';
    wblock(lf_block, buf);

    close(fd);
    sync();
    if (!quiet) printf("Done: %u MiB, %u KiB free.\n", (blocks >> (20 - log_bs)), free_blocks * (bs / 1024));
    return 0;
}
