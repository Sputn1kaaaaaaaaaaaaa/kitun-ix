/* ext2 filesystem driver (read/write).
 *
 * Supports revision 0/1 filesystems with 1-4 KiB blocks, any inode size,
 * the FILETYPE directory feature, sparse superblocks and large_file.
 * Unknown incompatible features refuse the mount; unknown read-only
 * compatible features force a read-only mount.
 *
 * All updates are written through to the disk immediately (the sector cache
 * in ata.c is write-through), so the filesystem is consistent whenever a
 * system call has returned - closing the VM window loses nothing.
 * Directory contents are cached as inode_t trees by the VFS; this file only
 * talks in terms of on-disk inode numbers.
 */
#include "kernel.h"

#define EXT2_MAGIC          0xEF53
#define INCOMPAT_FILETYPE   0x0002
#define RO_COMPAT_SPARSE    0x0001
#define RO_COMPAT_LARGEFILE 0x0002
#define EXT2_INDEX_FL       0x00001000
#define EXT2_ROOT_INO       2

#define S_IFMT  0xF000
#define S_IFREG 0x8000
#define S_IFDIR 0x4000

typedef struct {
    uint16_t mode, uid;
    uint32_t size, atime, ctime, mtime, dtime;
    uint16_t gid, links;
    uint32_t blocks, flags, osd1;
    uint32_t block[15];
    uint32_t generation, file_acl, size_high, faddr;
    uint8_t frag, fsize;
    uint16_t pad1, uid_high, gid_high;
    uint32_t reserved2;
} __attribute__((packed)) dinode_t;

typedef struct {
    uint32_t block_bitmap, inode_bitmap, inode_table;
    uint16_t free_blocks, free_inodes, used_dirs, pad;
    uint32_t reserved[3];
} __attribute__((packed)) gd_t;

typedef struct {
    uint32_t ino;
    uint16_t rec_len;
    uint8_t name_len, ftype;
} __attribute__((packed)) dhdr_t;

typedef struct ext2fs {
    int dev, ro;
    uint32_t bs, log;            /* block size and log2(block size) */
    uint32_t fdb, blocks_count, inodes_count, bpg, ipg, isz, ngroups;
    uint32_t gdt_block, gdt_blocks, first_ino;
    int filetype;
    uint8_t sb[1024];
    uint8_t *gdt;
} ext2fs_t;

#define SB32(fs, off) (*(uint32_t *)((fs)->sb + (off)))
#define SB16(fs, off) (*(uint16_t *)((fs)->sb + (off)))
#define GD(fs, g) ((gd_t *)((fs)->gdt + (g) * 32))

/* ---------- low level ---------- */

static int bread(ext2fs_t *fs, uint32_t b, uint32_t off, void *buf, uint32_t n)
{
    return disk_read(fs->dev, (b << fs->log) + off, buf, n) == (int)n ? 0 : -EIO;
}

static int bwrite(ext2fs_t *fs, uint32_t b, uint32_t off, const void *buf, uint32_t n)
{
    return disk_write(fs->dev, (b << fs->log) + off, buf, n) == (int)n ? 0 : -EIO;
}

static int bzero_block(ext2fs_t *fs, uint32_t b)
{
    static uint8_t zeros[4096];
    return bwrite(fs, b, 0, zeros, fs->bs);
}

static void write_sb(ext2fs_t *fs)
{
    SB32(fs, 48) = now_epoch();   /* s_wtime */
    disk_write(fs->dev, 1024, fs->sb, 1024);
}

static void write_gd(ext2fs_t *fs, uint32_t g)
{
    uint32_t off = g * 32;
    bwrite(fs, fs->gdt_block + (off >> fs->log), off & (fs->bs - 1), fs->gdt + off, 32);
}

static uint32_t group_blocks(ext2fs_t *fs, uint32_t g)
{
    return g == fs->ngroups - 1 ? fs->blocks_count - fs->fdb - g * fs->bpg : fs->bpg;
}

static int read_inode(ext2fs_t *fs, uint32_t ino, dinode_t *di)
{
    if (ino == 0 || ino > fs->inodes_count) return -EIO;
    uint32_t g = (ino - 1) / fs->ipg, idx = (ino - 1) % fs->ipg;
    uint32_t off = idx * fs->isz;
    return bread(fs, GD(fs, g)->inode_table + (off >> fs->log), off & (fs->bs - 1), di, sizeof *di);
}

static int write_inode(ext2fs_t *fs, uint32_t ino, const dinode_t *di)
{
    uint32_t g = (ino - 1) / fs->ipg, idx = (ino - 1) % fs->ipg;
    uint32_t off = idx * fs->isz;
    return bwrite(fs, GD(fs, g)->inode_table + (off >> fs->log), off & (fs->bs - 1), di, sizeof *di);
}

/* ---------- allocation ---------- */

static uint32_t balloc(ext2fs_t *fs, uint32_t goal_group)
{
    if (SB32(fs, 12) == 0) return 0;
    uint8_t *bm = kmalloc(fs->bs);
    if (!bm) return 0;
    for (uint32_t k = 0; k < fs->ngroups; k++) {
        uint32_t g = (goal_group + k) % fs->ngroups;
        gd_t *gd = GD(fs, g);
        if (!gd->free_blocks) continue;
        if (bread(fs, gd->block_bitmap, 0, bm, fs->bs)) continue;
        uint32_t n = group_blocks(fs, g);
        for (uint32_t i = 0; i < n; i++) {
            if (bm[i >> 3] & (1 << (i & 7))) continue;
            bm[i >> 3] |= 1 << (i & 7);
            bwrite(fs, gd->block_bitmap, i >> 3, &bm[i >> 3], 1);
            gd->free_blocks--;
            write_gd(fs, g);
            SB32(fs, 12)--;
            write_sb(fs);
            kfree(bm);
            uint32_t b = fs->fdb + g * fs->bpg + i;
            bzero_block(fs, b);
            return b;
        }
    }
    kfree(bm);
    return 0;
}

static void bfree(ext2fs_t *fs, uint32_t b)
{
    if (b < fs->fdb || b >= fs->blocks_count) return;
    uint32_t g = (b - fs->fdb) / fs->bpg, i = (b - fs->fdb) % fs->bpg;
    gd_t *gd = GD(fs, g);
    uint8_t byte;
    bread(fs, gd->block_bitmap, i >> 3, &byte, 1);
    if (!(byte & (1 << (i & 7)))) return;
    byte &= ~(1 << (i & 7));
    bwrite(fs, gd->block_bitmap, i >> 3, &byte, 1);
    gd->free_blocks++;
    write_gd(fs, g);
    SB32(fs, 12)++;
    write_sb(fs);
}

static uint32_t ialloc(ext2fs_t *fs, int is_dir, uint32_t goal_group)
{
    if (SB32(fs, 16) == 0) return 0;
    uint8_t *bm = kmalloc(fs->bs);
    if (!bm) return 0;
    for (uint32_t k = 0; k < fs->ngroups; k++) {
        uint32_t g = (goal_group + k) % fs->ngroups;
        gd_t *gd = GD(fs, g);
        if (!gd->free_inodes) continue;
        if (bread(fs, gd->inode_bitmap, 0, bm, fs->bs)) continue;
        for (uint32_t i = 0; i < fs->ipg; i++) {
            uint32_t ino = g * fs->ipg + i + 1;
            if (ino < fs->first_ino || (bm[i >> 3] & (1 << (i & 7)))) continue;
            bm[i >> 3] |= 1 << (i & 7);
            bwrite(fs, gd->inode_bitmap, i >> 3, &bm[i >> 3], 1);
            gd->free_inodes--;
            if (is_dir) gd->used_dirs++;
            write_gd(fs, g);
            SB32(fs, 16)--;
            write_sb(fs);
            kfree(bm);
            /* clear the whole on-disk inode, including any extra space */
            uint8_t z[256];
            memset(z, 0, sizeof z);
            uint32_t off = i * fs->isz;
            for (uint32_t done = 0; done < fs->isz; done += sizeof z) {
                uint32_t n = fs->isz - done < sizeof z ? fs->isz - done : sizeof z;
                bwrite(fs, gd->inode_table + ((off + done) >> fs->log), (off + done) & (fs->bs - 1), z, n);
            }
            return ino;
        }
    }
    kfree(bm);
    return 0;
}

static void ifree(ext2fs_t *fs, uint32_t ino, int is_dir)
{
    uint32_t g = (ino - 1) / fs->ipg, i = (ino - 1) % fs->ipg;
    gd_t *gd = GD(fs, g);
    uint8_t byte;
    bread(fs, gd->inode_bitmap, i >> 3, &byte, 1);
    if (!(byte & (1 << (i & 7)))) return;
    byte &= ~(1 << (i & 7));
    bwrite(fs, gd->inode_bitmap, i >> 3, &byte, 1);
    gd->free_inodes++;
    if (is_dir && gd->used_dirs) gd->used_dirs--;
    write_gd(fs, g);
    SB32(fs, 16)++;
    write_sb(fs);
}

/* ---------- block mapping ---------- */

/* Map logical block lb of an inode to a disk block. With create, allocate the
 * block (and any indirect blocks) when missing; *dirty is set when di changed. */
static uint32_t bmap(ext2fs_t *fs, dinode_t *di, uint32_t ino, uint32_t lb, int create, int *dirty)
{
    uint32_t ppb = fs->bs / 4;
    uint32_t goal = (ino - 1) / fs->ipg;
    uint32_t sectors = fs->bs / 512;
    if (lb < 12) {
        if (!di->block[lb] && create) {
            uint32_t b = balloc(fs, goal);
            if (!b) return 0;
            di->block[lb] = b;
            di->blocks += sectors;
            *dirty = 1;
        }
        return di->block[lb];
    }
    lb -= 12;
    uint32_t idx[3], levels, root;
    if (lb < ppb) { levels = 1; root = 12; idx[0] = lb; }
    else if ((lb -= ppb) < ppb * ppb) { levels = 2; root = 13; idx[0] = lb / ppb; idx[1] = lb % ppb; }
    else {
        lb -= ppb * ppb;
        levels = 3; root = 14;
        idx[0] = lb / (ppb * ppb); idx[1] = (lb / ppb) % ppb; idx[2] = lb % ppb;
        if (idx[0] >= ppb) return 0;
    }
    uint32_t cur = di->block[root];
    if (!cur) {
        if (!create) return 0;
        if (!(cur = balloc(fs, goal))) return 0;
        di->block[root] = cur;
        di->blocks += sectors;
        *dirty = 1;
    }
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t next;
        if (bread(fs, cur, idx[l] * 4, &next, 4)) return 0;
        if (!next) {
            if (!create) return 0;
            if (!(next = balloc(fs, goal))) return 0;
            bwrite(fs, cur, idx[l] * 4, &next, 4);
            di->blocks += sectors;
            *dirty = 1;
        }
        cur = next;
    }
    return cur;
}

static void free_tree(ext2fs_t *fs, uint32_t b, int level)
{
    if (!b) return;
    if (level > 0) {
        uint32_t *p = kmalloc(fs->bs);
        if (p && bread(fs, b, 0, p, fs->bs) == 0)
            for (uint32_t i = 0; i < fs->bs / 4; i++) free_tree(fs, p[i], level - 1);
        kfree(p);
    }
    bfree(fs, b);
}

static void free_all_blocks(ext2fs_t *fs, dinode_t *di)
{
    if ((di->mode & S_IFMT) != S_IFREG && (di->mode & S_IFMT) != S_IFDIR) return;
    for (int i = 0; i < 12; i++) free_tree(fs, di->block[i], 0);
    free_tree(fs, di->block[12], 1);
    free_tree(fs, di->block[13], 2);
    free_tree(fs, di->block[14], 3);
    memset(di->block, 0, sizeof di->block);
    di->blocks = 0;
    di->size = 0;
    di->size_high = 0;
}

/* ---------- mount ---------- */

int ext2_probe(int dev)
{
    uint16_t magic;
    if (!disk_present(dev)) return 0;
    if (disk_read(dev, 1024 + 56, &magic, 2) != 2) return 0;
    return magic == EXT2_MAGIC;
}

static int ftype_of(int type) { return type == KX_T_DIR ? 2 : 1; }

static void fill_vnode(ext2fs_t *fs, inode_t *n, uint32_t ino, const dinode_t *di)
{
    n->fs = fs;
    n->dino = ino;
    n->mode = di->mode & 07777;
    n->uid = di->uid | (uint32_t)di->uid_high << 16;
    n->gid = di->gid | (uint32_t)di->gid_high << 16;
    n->size = di->size;
    n->mtime = di->mtime;
    n->nlink = di->links;
    n->ino = ino;
}

inode_t *ext2_mount(int dev, int ro, int *err)
{
    if (!ext2_probe(dev)) { *err = -EINVAL; return NULL; }
    ext2fs_t *fs = kzalloc(sizeof *fs);
    if (!fs) { *err = -ENOMEM; return NULL; }
    fs->dev = dev;
    disk_read(dev, 1024, fs->sb, 1024);
    uint32_t log_bs = SB32(fs, 24);
    if (log_bs > 2) { kprintf("ext2: block size too large\n"); goto bad; }
    fs->bs = 1024u << log_bs;
    fs->log = 10 + log_bs;
    fs->inodes_count = SB32(fs, 0);
    fs->blocks_count = SB32(fs, 4);
    fs->fdb = SB32(fs, 20);
    fs->bpg = SB32(fs, 32);
    fs->ipg = SB32(fs, 40);
    uint32_t rev = SB32(fs, 76);
    fs->isz = rev >= 1 ? SB16(fs, 88) : 128;
    fs->first_ino = rev >= 1 ? SB32(fs, 84) : 11;
    uint32_t incompat = rev >= 1 ? SB32(fs, 96) : 0;
    uint32_t ro_compat = rev >= 1 ? SB32(fs, 100) : 0;
    if (incompat & ~INCOMPAT_FILETYPE) {
        kprintf("ext2: unsupported incompatible features 0x%x\n", incompat);
        goto bad;
    }
    if (ro_compat & ~(RO_COMPAT_SPARSE | RO_COMPAT_LARGEFILE)) {
        kprintf("ext2: unsupported ro_compat features 0x%x, mounting read-only\n", ro_compat);
        ro = 1;
    }
    if (fs->isz < 128 || fs->isz > fs->bs || !fs->bpg || !fs->ipg) goto bad;
    fs->filetype = (incompat & INCOMPAT_FILETYPE) != 0;
    fs->ro = ro;
    fs->ngroups = (fs->blocks_count - fs->fdb + fs->bpg - 1) / fs->bpg;
    fs->gdt_block = fs->fdb + 1;
    fs->gdt_blocks = (fs->ngroups * 32 + fs->bs - 1) / fs->bs;
    fs->gdt = kmalloc(fs->gdt_blocks * fs->bs);
    if (!fs->gdt) { kfree(fs); *err = -ENOMEM; return NULL; }
    for (uint32_t i = 0; i < fs->gdt_blocks; i++)
        bread(fs, fs->gdt_block + i, 0, fs->gdt + i * fs->bs, fs->bs);

    dinode_t di;
    if (read_inode(fs, EXT2_ROOT_INO, &di) || (di.mode & S_IFMT) != S_IFDIR) goto bad;
    if (!ro) {
        SB32(fs, 44) = now_epoch();          /* s_mtime */
        SB16(fs, 52)++;                      /* s_mnt_count */
        write_sb(fs);
    }
    inode_t *r = vfs_new_child(NULL, "", KX_T_DIR);
    fill_vnode(fs, r, EXT2_ROOT_INO, &di);
    return r;
bad:
    kfree(fs->gdt);
    kfree(fs);
    *err = -EINVAL;
    return NULL;
}

void ext2_unmount(ext2fs_t *fs) { (void)fs; ata_flush(); }
int ext2_is_ro(ext2fs_t *fs) { return fs->ro; }

void ext2_statfs(ext2fs_t *fs, struct kx_statfs *st)
{
    strcpy(st->fstype, "ext2");
    st->bsize = fs->bs;
    st->blocks = fs->blocks_count;
    st->bfree = SB32(fs, 12);
    st->files = fs->inodes_count;
    st->ffree = SB32(fs, 16);
    st->flags = fs->ro ? MNT_RDONLY : 0;
}

/* ---------- directories ---------- */

static uint32_t name_len_of(ext2fs_t *fs, dhdr_t *h)
{
    return fs->filetype ? h->name_len : (uint32_t)h->name_len | (uint32_t)h->ftype << 8;
}

int ext2_load_dir(inode_t *dir)
{
    ext2fs_t *fs = dir->fs;
    dinode_t di;
    if (read_inode(fs, dir->dino, &di)) return -EIO;
    uint8_t *buf = kmalloc(fs->bs);
    if (!buf) return -ENOMEM;
    uint32_t nblocks = di.size >> fs->log;
    int dirty = 0;
    for (uint32_t lb = 0; lb < nblocks; lb++) {
        uint32_t pb = bmap(fs, &di, dir->dino, lb, 0, &dirty);
        if (!pb || bread(fs, pb, 0, buf, fs->bs)) continue;
        for (uint32_t off = 0; off + 8 <= fs->bs; ) {
            dhdr_t *h = (dhdr_t *)(buf + off);
            if (h->rec_len < 8 || off + h->rec_len > fs->bs) break;
            uint32_t nl = name_len_of(fs, h);
            char *nm = (char *)(h + 1);
            if (h->ino && nl > 0 && nl < 60 && !(nl == 1 && nm[0] == '.') &&
                !(nl == 2 && nm[0] == '.' && nm[1] == '.')) {
                dinode_t ci;
                if (read_inode(fs, h->ino, &ci) == 0) {
                    uint32_t t = ci.mode & S_IFMT;
                    if (t == S_IFREG || t == S_IFDIR) {
                        char name[60];
                        memcpy(name, nm, nl);
                        name[nl] = 0;
                        inode_t *c = vfs_new_child(dir, name, t == S_IFDIR ? KX_T_DIR : KX_T_FILE);
                        if (c) fill_vnode(fs, c, h->ino, &ci);
                    }
                }
            }
            off += h->rec_len;
        }
    }
    kfree(buf);
    return 0;
}

static int add_entry(ext2fs_t *fs, uint32_t dir_ino, const char *name, uint32_t ino, int ftype)
{
    dinode_t di;
    if (read_inode(fs, dir_ino, &di)) return -EIO;
    uint32_t nl = strlen(name);
    uint32_t need = (8 + nl + 3) & ~3u;
    uint8_t *buf = kmalloc(fs->bs);
    if (!buf) return -ENOMEM;
    int dirty = 0, err = 0;
    uint32_t nblocks = di.size >> fs->log;
    if (di.flags & EXT2_INDEX_FL) { di.flags &= ~EXT2_INDEX_FL; dirty = 1; }   /* we write linear dirs */
    for (uint32_t lb = 0; lb < nblocks; lb++) {
        uint32_t pb = bmap(fs, &di, dir_ino, lb, 0, &dirty);
        if (!pb || bread(fs, pb, 0, buf, fs->bs)) continue;
        for (uint32_t off = 0; off + 8 <= fs->bs; ) {
            dhdr_t *h = (dhdr_t *)(buf + off);
            if (h->rec_len < 8 || off + h->rec_len > fs->bs) break;
            uint32_t used = h->ino ? (8 + name_len_of(fs, h) + 3) & ~3u : 0;
            if (h->rec_len - used >= need) {
                dhdr_t *e = h;
                if (used) {
                    e = (dhdr_t *)(buf + off + used);
                    e->rec_len = h->rec_len - used;
                    h->rec_len = used;
                }
                e->ino = ino;
                e->name_len = nl;
                e->ftype = fs->filetype ? ftype : 0;
                memcpy(e + 1, name, nl);
                err = bwrite(fs, pb, 0, buf, fs->bs);
                goto out;
            }
            off += h->rec_len;
        }
    }
    /* no room: append a new block */
    {
        uint32_t pb = bmap(fs, &di, dir_ino, nblocks, 1, &dirty);
        if (!pb) { err = -ENOSPC; goto out; }
        memset(buf, 0, fs->bs);
        dhdr_t *e = (dhdr_t *)buf;
        e->ino = ino;
        e->rec_len = fs->bs;
        e->name_len = nl;
        e->ftype = fs->filetype ? ftype : 0;
        memcpy(e + 1, name, nl);
        err = bwrite(fs, pb, 0, buf, fs->bs);
        di.size += fs->bs;
        dirty = 1;
    }
out:
    if (dirty) {
        di.mtime = di.ctime = now_epoch();
        write_inode(fs, dir_ino, &di);
    } else {
        di.mtime = di.ctime = now_epoch();
        write_inode(fs, dir_ino, &di);
    }
    kfree(buf);
    return err;
}

/* Remove `name` from a directory, or with set_ino != 0 repoint it. */
static int edit_entry(ext2fs_t *fs, uint32_t dir_ino, const char *name, int remove, uint32_t set_ino)
{
    dinode_t di;
    if (read_inode(fs, dir_ino, &di)) return -EIO;
    uint32_t nl = strlen(name);
    uint8_t *buf = kmalloc(fs->bs);
    if (!buf) return -ENOMEM;
    int dirty = 0, err = -ENOENT;
    uint32_t nblocks = di.size >> fs->log;
    for (uint32_t lb = 0; lb < nblocks && err == -ENOENT; lb++) {
        uint32_t pb = bmap(fs, &di, dir_ino, lb, 0, &dirty);
        if (!pb || bread(fs, pb, 0, buf, fs->bs)) continue;
        dhdr_t *prev = NULL;
        for (uint32_t off = 0; off + 8 <= fs->bs; ) {
            dhdr_t *h = (dhdr_t *)(buf + off);
            if (h->rec_len < 8 || off + h->rec_len > fs->bs) break;
            if (h->ino && name_len_of(fs, h) == nl && !memcmp(h + 1, name, nl)) {
                if (!remove) h->ino = set_ino;
                else if (prev) prev->rec_len += h->rec_len;
                else h->ino = 0;
                err = bwrite(fs, pb, 0, buf, fs->bs);
                break;
            }
            prev = h;
            off += h->rec_len;
        }
    }
    if (err == 0) {
        if (di.flags & EXT2_INDEX_FL) di.flags &= ~EXT2_INDEX_FL;
        di.mtime = di.ctime = now_epoch();
        write_inode(fs, dir_ino, &di);
    }
    kfree(buf);
    return err;
}

static int adjust_links(ext2fs_t *fs, uint32_t ino, int delta, uint32_t *out)
{
    dinode_t di;
    if (read_inode(fs, ino, &di)) return -EIO;
    di.links += delta;
    di.ctime = now_epoch();
    if (out) *out = di.links;
    return write_inode(fs, ino, &di);
}

int ext2_create(inode_t *dir, inode_t *n)
{
    ext2fs_t *fs = dir->fs;
    if (fs->ro) return -EROFS;
    int is_dir = n->type == KX_T_DIR;
    uint32_t goal = (dir->dino - 1) / fs->ipg;
    uint32_t ino = ialloc(fs, is_dir, goal);
    if (!ino) return -ENOSPC;
    dinode_t di;
    memset(&di, 0, sizeof di);
    di.mode = (is_dir ? S_IFDIR : S_IFREG) | (n->mode & 07777);
    di.uid = n->uid & 0xFFFF; di.uid_high = n->uid >> 16;
    di.gid = n->gid & 0xFFFF; di.gid_high = n->gid >> 16;
    di.atime = di.ctime = di.mtime = now_epoch();
    di.links = is_dir ? 2 : 1;
    if (is_dir) {
        uint32_t b = balloc(fs, goal);
        if (!b) { ifree(fs, ino, 1); return -ENOSPC; }
        uint8_t *buf = kzalloc(fs->bs);
        if (!buf) { bfree(fs, b); ifree(fs, ino, 1); return -ENOMEM; }
        dhdr_t *dot = (dhdr_t *)buf;
        dot->ino = ino; dot->rec_len = 12; dot->name_len = 1; dot->ftype = fs->filetype ? 2 : 0;
        buf[8] = '.';
        dhdr_t *dd = (dhdr_t *)(buf + 12);
        dd->ino = dir->dino; dd->rec_len = fs->bs - 12; dd->name_len = 2; dd->ftype = fs->filetype ? 2 : 0;
        buf[20] = '.'; buf[21] = '.';
        bwrite(fs, b, 0, buf, fs->bs);
        kfree(buf);
        di.block[0] = b;
        di.blocks = fs->bs / 512;
        di.size = fs->bs;
    }
    write_inode(fs, ino, &di);
    int err = add_entry(fs, dir->dino, n->name, ino, ftype_of(n->type));
    if (err) {
        free_all_blocks(fs, &di);
        ifree(fs, ino, is_dir);
        return err;
    }
    if (is_dir) adjust_links(fs, dir->dino, 1, &dir->nlink);
    n->fs = fs;
    n->dino = ino;
    n->ino = ino;
    n->nlink = di.links;
    n->size = di.size;
    n->mtime = di.mtime;
    dir->mtime = now_epoch();
    return 0;
}

int ext2_remove(inode_t *dir, inode_t *n)
{
    ext2fs_t *fs = n->fs;
    if (fs->ro) return -EROFS;
    int err = edit_entry(fs, dir->dino, n->name, 1, 0);
    if (err) return err;
    if (n->type == KX_T_DIR) {
        adjust_links(fs, dir->dino, -1, &dir->nlink);
        dinode_t di;
        read_inode(fs, n->dino, &di);
        di.links = 0;
        write_inode(fs, n->dino, &di);
        n->nlink = 0;
    } else {
        adjust_links(fs, n->dino, -1, &n->nlink);
    }
    return 0;
}

/* Last reference to an unlinked inode is gone: give its space back. */
void ext2_release(inode_t *n)
{
    ext2fs_t *fs = n->fs;
    if (fs->ro || n->nlink) return;
    dinode_t di;
    if (read_inode(fs, n->dino, &di) || di.links) return;
    int is_dir = (di.mode & S_IFMT) == S_IFDIR;
    free_all_blocks(fs, &di);
    di.dtime = now_epoch();
    write_inode(fs, n->dino, &di);
    ifree(fs, n->dino, is_dir);
}

int ext2_rename(inode_t *odir, inode_t *n, inode_t *ndir, const char *newname)
{
    ext2fs_t *fs = n->fs;
    if (fs->ro) return -EROFS;
    int err = add_entry(fs, ndir->dino, newname, n->dino, ftype_of(n->type));
    if (err) return err;
    err = edit_entry(fs, odir->dino, n->name, 1, 0);
    if (err) return err;
    if (n->type == KX_T_DIR && odir != ndir) {
        edit_entry(fs, n->dino, "..", 0, ndir->dino);
        adjust_links(fs, odir->dino, -1, &odir->nlink);
        adjust_links(fs, ndir->dino, 1, &ndir->nlink);
    }
    return 0;
}

/* ---------- file data ---------- */

int ext2_read(inode_t *n, char *buf, uint32_t len, uint32_t off)
{
    ext2fs_t *fs = n->fs;
    if (off >= n->size) return 0;
    if (len > n->size - off) len = n->size - off;
    dinode_t di;
    if (read_inode(fs, n->dino, &di)) return -EIO;
    uint32_t done = 0;
    int dirty = 0;
    while (done < len) {
        uint32_t pos = off + done;
        uint32_t lb = pos >> fs->log, bo = pos & (fs->bs - 1);
        uint32_t chunk = fs->bs - bo;
        if (chunk > len - done) chunk = len - done;
        uint32_t pb = bmap(fs, &di, n->dino, lb, 0, &dirty);
        if (pb) { if (bread(fs, pb, bo, buf + done, chunk)) return done ? (int)done : -EIO; }
        else memset(buf + done, 0, chunk);    /* sparse hole */
        done += chunk;
    }
    return (int)done;
}

int ext2_write(inode_t *n, const char *buf, uint32_t len, uint32_t off)
{
    ext2fs_t *fs = n->fs;
    if (fs->ro) return -EROFS;
    dinode_t di;
    if (read_inode(fs, n->dino, &di)) return -EIO;
    uint32_t done = 0;
    int dirty = 0, err = 0;
    while (done < len) {
        uint32_t pos = off + done;
        uint32_t lb = pos >> fs->log, bo = pos & (fs->bs - 1);
        uint32_t chunk = fs->bs - bo;
        if (chunk > len - done) chunk = len - done;
        uint32_t pb = bmap(fs, &di, n->dino, lb, 1, &dirty);
        if (!pb) { err = -ENOSPC; break; }
        if (bwrite(fs, pb, bo, buf + done, chunk)) { err = -EIO; break; }
        done += chunk;
    }
    if (off + done > di.size) di.size = off + done;
    di.mtime = di.ctime = now_epoch();
    write_inode(fs, n->dino, &di);
    n->size = di.size;
    n->mtime = di.mtime;
    return done ? (int)done : err;
}

int ext2_truncate(inode_t *n)
{
    ext2fs_t *fs = n->fs;
    if (fs->ro) return -EROFS;
    dinode_t di;
    if (read_inode(fs, n->dino, &di)) return -EIO;
    free_all_blocks(fs, &di);
    di.mtime = di.ctime = now_epoch();
    write_inode(fs, n->dino, &di);
    n->size = 0;
    n->mtime = di.mtime;
    return 0;
}

int ext2_sync_meta(inode_t *n)
{
    ext2fs_t *fs = n->fs;
    if (fs->ro) return -EROFS;
    dinode_t di;
    if (read_inode(fs, n->dino, &di)) return -EIO;
    di.mode = (di.mode & S_IFMT) | (n->mode & 07777);
    di.uid = n->uid & 0xFFFF; di.uid_high = n->uid >> 16;
    di.gid = n->gid & 0xFFFF; di.gid_high = n->gid >> 16;
    di.ctime = now_epoch();
    return write_inode(fs, n->dino, &di);
}
