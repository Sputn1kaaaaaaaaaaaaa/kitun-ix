/* VFS: an in-memory inode tree that is either pure ramfs or a cache of an
 * ext2 filesystem on disk, plus device nodes, /proc, pipes, mounts and the
 * file-descriptor system calls.
 *
 * Every inode_t either lives only in memory (fs == NULL) or mirrors an
 * on-disk ext2 inode (fs != NULL, dino = its number). Directories on disk are
 * read lazily the first time they are searched or listed and then stay
 * cached; inodes are never evicted, so raw inode_t pointers stay valid.
 * A directory with `mounted` set is a mount point: path lookups continue in
 * the mounted directory instead.
 */
#include "kernel.h"

static inode_t *root;
static uint32_t next_ino = 1000000;   /* ramfs inode numbers (ext2 uses its own) */

/* ---------- mount table ---------- */

typedef struct {
    int used;
    char src[32], dst[64], type[8];
    inode_t *mp, *root;
    struct ext2fs *fs;
} mount_t;

static mount_t mounts[16];

static void add_mount(const char *src, const char *dst, const char *type,
                      inode_t *mp, inode_t *r, struct ext2fs *fs)
{
    for (int i = 0; i < 16; i++) {
        if (mounts[i].used) continue;
        mounts[i].used = 1;
        strlcpy(mounts[i].src, src, sizeof mounts[i].src);
        strlcpy(mounts[i].dst, dst, sizeof mounts[i].dst);
        strlcpy(mounts[i].type, type, sizeof mounts[i].type);
        mounts[i].mp = mp;
        mounts[i].root = r;
        mounts[i].fs = fs;
        return;
    }
}

/* Mount entry whose target is the longest prefix of an absolute path. */
static mount_t *mount_for(const char *abs)
{
    mount_t *best = NULL;
    uint32_t bl = 0;
    for (int i = 0; i < 16; i++) {
        if (!mounts[i].used) continue;
        const char *d = mounts[i].dst;
        uint32_t l = strlen(d);
        int match = !strcmp(d, "/") || (!strncmp(abs, d, l) && (abs[l] == 0 || abs[l] == '/'));
        if (match && (!best || l > bl)) { best = &mounts[i]; bl = l; }
    }
    return best;
}

/* ---------- inode tree ---------- */

static inode_t *inode_new(inode_t *parent, const char *name, int type)
{
    inode_t *n = kzalloc(sizeof *n);
    if (!n) return NULL;
    strlcpy(n->name, name, sizeof n->name);
    n->type = type;
    n->ino = next_ino++;
    n->mtime = now_epoch();
    n->uid = current ? current->euid : 0;
    n->gid = current ? current->egid : 0;
    n->mode = type == KX_T_DIR ? 0755 : type == KX_T_CHR ? 0666 : type == KX_T_BLK ? 0600 : 0644;
    n->nlink = type == KX_T_DIR ? 2 : 1;
    n->parent = parent ? parent : n;
    if (parent) {
        /* keep children sorted by name */
        inode_t **pp = &parent->child;
        while (*pp && strcmp((*pp)->name, name) < 0) pp = &(*pp)->next;
        n->next = *pp;
        *pp = n;
    }
    return n;
}

inode_t *vfs_new_child(inode_t *parent, const char *name, int type) { return inode_new(parent, name, type); }

static void dir_load(inode_t *d)
{
    if (d->fs && !d->loaded && d->type == KX_T_DIR) {
        d->loaded = 1;
        ext2_load_dir(d);
    }
}

static inode_t *follow(inode_t *n)
{
    while (n && n->mounted) n = n->mounted;
    return n;
}

/* Raw child lookup (no mount following). */
static inode_t *dir_find(inode_t *dir, const char *name, uint32_t len)
{
    dir_load(dir);
    for (inode_t *c = dir->child; c; c = c->next)
        if (strlen(c->name) == len && !strncmp(c->name, name, len)) return c;
    return NULL;
}

static inode_t *lookup_child(inode_t *dir, const char *name, uint32_t len)
{
    return follow(dir_find(dir, name, len));
}

static void detach(inode_t *n)
{
    inode_t **pp = &n->parent->child;
    while (*pp && *pp != n) pp = &(*pp)->next;
    if (*pp) *pp = n->next;
    n->next = NULL;
}

static void attach(inode_t *dir, inode_t *n)
{
    n->parent = dir;
    inode_t **pp = &dir->child;
    while (*pp && strcmp((*pp)->name, n->name) < 0) pp = &(*pp)->next;
    n->next = *pp;
    *pp = n;
}

static void inode_free(inode_t *n)
{
    if (n->fs) ext2_release(n);
    else if (n->cap) kfree(n->data);   /* cap 0: data is borrowed from the initrd */
    kfree(n);
}

static int fs_ro(inode_t *n) { return n->rofs || (n->fs && ext2_is_ro(n->fs)); }

static void mark_ro(inode_t *n)
{
    n->rofs = 1;
    for (inode_t *c = n->child; c; c = c->next) mark_ro(c);
}

/* Create a file or directory in dir, on disk when dir lives on disk. */
static inode_t *create_child(inode_t *dir, const char *name, int type, int *err)
{
    if (fs_ro(dir)) { *err = -EROFS; return NULL; }
    inode_t *n = inode_new(dir, name, type);
    if (!n) { *err = -ENOMEM; return NULL; }
    if (dir->fs) {
        n->loaded = 1;   /* brand-new directory: nothing to read from disk */
        int e = ext2_create(dir, n);
        if (e) { detach(n); kfree(n); *err = e; return NULL; }
    }
    return n;
}

/* Normalize `path` (relative to `cwd`) into an absolute path without . or .. */
int path_normalize(const char *cwd, const char *path, char *out, uint32_t outsz)
{
    char tmp[512];
    if (path[0] == '/') strlcpy(tmp, path, sizeof tmp);
    else {
        uint32_t cl = strlen(cwd), pl = strlen(path);
        if (cl + pl + 2 > sizeof tmp) return -ENAMETOOLONG;
        memcpy(tmp, cwd, cl);
        tmp[cl] = '/';
        memcpy(tmp + cl + 1, path, pl + 1);
    }
    uint32_t o = 0;
    out[o++] = '/';
    const char *s = tmp;
    while (*s) {
        while (*s == '/') s++;
        if (!*s) break;
        const char *e = s;
        while (*e && *e != '/') e++;
        uint32_t len = e - s;
        if (len == 1 && s[0] == '.') { s = e; continue; }
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (o > 1) { o--; while (o > 1 && out[o - 1] != '/') o--; if (o > 1) o--; }
            if (o == 0) o = 1;
            s = e;
            continue;
        }
        if (len >= 60) return -ENAMETOOLONG;
        if (o > 1) { if (o + 1 >= outsz) return -ENAMETOOLONG; out[o++] = '/'; }
        if (o + len + 1 >= outsz) return -ENAMETOOLONG;
        memcpy(out + o, s, len);
        o += len;
        s = e;
    }
    out[o] = 0;
    return 0;
}

/* Unix permission check against the caller's effective uid/gid. */
int vfs_permission(inode_t *n, int want)
{
    if (!current || current->euid == 0) {
        /* root may do anything, except execute a file with no x bit at all */
        if ((want & MAY_X) && n->type == KX_T_FILE && !(n->mode & 0111)) return -EACCES;
        return 0;
    }
    uint32_t bits;
    if (current->euid == n->uid) bits = (n->mode >> 6) & 7;
    else if (current->egid == n->gid) bits = (n->mode >> 3) & 7;
    else bits = n->mode & 7;
    return (bits & (uint32_t)want) == (uint32_t)want ? 0 : -EACCES;
}

static inode_t *lookup_abs_err(const char *abs, int *err)
{
    inode_t *n = follow(root);
    const char *s = abs;
    while (*s) {
        while (*s == '/') s++;
        if (!*s) break;
        const char *e = s;
        while (*e && *e != '/') e++;
        if (n->type != KX_T_DIR) { *err = -ENOTDIR; return NULL; }
        if (vfs_permission(n, MAY_X)) { *err = -EACCES; return NULL; }
        n = lookup_child(n, s, e - s);
        if (!n) { *err = -ENOENT; return NULL; }
        s = e;
    }
    return n;
}

inode_t *vfs_lookup_err(const char *path, int *err)
{
    char abs[256];
    int e = path_normalize(current ? current->cwd : "/", path, abs, sizeof abs);
    if (e < 0) { *err = e; return NULL; }
    return lookup_abs_err(abs, err);
}

inode_t *vfs_lookup(const char *path)
{
    int err;
    return vfs_lookup_err(path, &err);
}

/* May the caller add/remove entries in dir (and remove `victim` from it)? */
static int may_modify_dir(inode_t *dir, inode_t *victim)
{
    if (fs_ro(dir)) return -EROFS;
    int err = vfs_permission(dir, MAY_W | MAY_X);
    if (err) return err;
    if (victim && (dir->mode & S_ISVTX) && current->euid != 0 &&
        current->euid != victim->uid && current->euid != dir->uid)
        return -EPERM;   /* sticky directory such as /tmp */
    return 0;
}

/* Resolve the parent directory of `path`; copies the last component to name. */
static int lookup_parent_err(const char *path, inode_t **dir, char *name)
{
    char abs[256];
    int err = path_normalize(current->cwd, path, abs, sizeof abs);
    if (err) return err;
    if (!strcmp(abs, "/")) return -EEXIST;
    char *slash = strrchr(abs, '/');
    strlcpy(name, slash + 1, 60);
    if (slash == abs) slash[1] = 0; else *slash = 0;
    inode_t *d = lookup_abs_err(abs, &err);
    if (!d) return err;
    if (d->type != KX_T_DIR) return -ENOTDIR;
    *dir = d;
    return 0;
}

static inode_t *mkdir_p(const char *abs)
{
    inode_t *n = root;
    const char *s = abs;
    while (*s) {
        while (*s == '/') s++;
        if (!*s) break;
        const char *e = s;
        while (*e && *e != '/') e++;
        inode_t *c = dir_find(n, s, e - s);
        if (!c) {
            char name[60];
            uint32_t len = e - s < 59 ? e - s : 59;
            memcpy(name, s, len); name[len] = 0;
            c = inode_new(n, name, KX_T_DIR);
        }
        n = c;
        s = e;
    }
    return n;
}

int vfs_read_inode(inode_t *n, char *buf, uint32_t len, uint32_t off)
{
    if (n->type != KX_T_FILE || n->gen) return -EINVAL;
    if (n->fs) return ext2_read(n, buf, len, off);
    if (off >= n->size) return 0;
    if (len > n->size - off) len = n->size - off;
    memcpy(buf, n->data + off, len);
    return (int)len;
}

/* ---------- devices and /proc ---------- */

static int dev_console_read(inode_t *i, char *b, uint32_t n, uint32_t o) { (void)i; (void)o; return tty_read(b, n); }
static int dev_console_write(inode_t *i, const char *b, uint32_t n, uint32_t o) { (void)i; (void)o; return tty_write(b, n); }
static int dev_null_read(inode_t *i, char *b, uint32_t n, uint32_t o) { (void)i; (void)b; (void)n; (void)o; return 0; }
static int dev_sink_write(inode_t *i, const char *b, uint32_t n, uint32_t o) { (void)i; (void)b; (void)o; return (int)n; }
static int dev_zero_read(inode_t *i, char *b, uint32_t n, uint32_t o) { (void)i; (void)o; memset(b, 0, n); return (int)n; }

static uint32_t rng_state = 0x12345678;
static int dev_random_read(inode_t *i, char *b, uint32_t n, uint32_t o)
{
    (void)i; (void)o;
    rng_state ^= ticks;
    for (uint32_t k = 0; k < n; k++) {
        rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
        b[k] = (char)rng_state;
    }
    return (int)n;
}

static int dev_disk_read(inode_t *i, char *b, uint32_t n, uint32_t o)
{
    if (o >= i->size) return 0;
    if (n > i->size - o) n = i->size - o;
    return disk_read(i->blkdev, o, b, n);
}

static int dev_disk_write(inode_t *i, const char *b, uint32_t n, uint32_t o)
{
    if (o >= i->size) return -ENOSPC;
    if (n > i->size - o) n = i->size - o;
    for (int k = 0; k < 16; k++)
        if (mounts[k].used && mounts[k].fs && mounts[k].src[5] == i->name[0] && !strcmp(mounts[k].src + 5, i->name))
            return -EBUSY;   /* don't scribble over a mounted filesystem */
    return disk_write(i->blkdev, o, b, n);
}

static int proc_meminfo(char *b, int max)
{
    return ksnprintf(b, max,
        "MemTotal:   %8u kB\nMemFree:    %8u kB\nMemUsed:    %8u kB\n"
        "HeapTotal:  %8u kB\nHeapUsed:   %8u kB\n",
        pmm_total_kb(), pmm_free_kb(), pmm_total_kb() - pmm_free_kb(),
        heap_total() / 1024, heap_used() / 1024);
}

static int proc_uptime(char *b, int max)
{
    return ksnprintf(b, max, "%u.%02u\n", ticks / HZ, ticks % HZ);
}

static int proc_version(char *b, int max)
{
    return ksnprintf(b, max, "%s version %s (%s) built " __DATE__ " " __TIME__ "\n",
                     KX_SYSNAME, KX_RELEASE, KX_MACHINE);
}

static int proc_cpuinfo(char *b, int max)
{
    char brand[64];
    cpu_brand(brand, sizeof brand);
    return ksnprintf(b, max, "processor  : 0\nmodel name : %s\ntimer      : %d Hz\n", brand, HZ);
}

static int proc_mounts(char *b, int max)
{
    int n = 0;
    for (int i = 0; i < 16 && n < max; i++) {
        if (!mounts[i].used) continue;
        int ro = mounts[i].fs ? ext2_is_ro(mounts[i].fs) : !strcmp(mounts[i].type, "proc") || mounts[i].root->rofs;
        n += ksnprintf(b + n, max - n, "%s %s %s %s 0 0\n", mounts[i].src, mounts[i].dst,
                       mounts[i].type, ro ? "ro" : "rw");
    }
    return n;
}

static int proc_disks(char *b, int max)
{
    int n = 0;
    for (int d = 0; d < 4 && n < max; d++)
        if (disk_present(d))
            n += ksnprintf(b + n, max - n, "hd%c %u %s\n", 'a' + d, disk_size(d) / 1024, disk_model(d));
    return n;
}

static void add_dev(inode_t *dir, const char *name,
                    int (*r)(inode_t *, char *, uint32_t, uint32_t),
                    int (*w)(inode_t *, const char *, uint32_t, uint32_t))
{
    inode_t *n = inode_new(dir, name, KX_T_CHR);
    n->dev_read = r;
    n->dev_write = w;
}

static void add_proc(inode_t *dir, const char *name, int (*gen)(char *, int))
{
    inode_t *n = inode_new(dir, name, KX_T_FILE);
    n->gen = gen;
    n->mode = 0444;
}

static inode_t *dev_dir, *proc_dir, *tmp_dir;

void vfs_init(void)
{
    root = inode_new(NULL, "", KX_T_DIR);
    root->mode = 0755;
    dev_dir = inode_new(root, "dev", KX_T_DIR);
    add_dev(dev_dir, "console", dev_console_read, dev_console_write);
    add_dev(dev_dir, "tty", dev_console_read, dev_console_write);
    add_dev(dev_dir, "null", dev_null_read, dev_sink_write);
    add_dev(dev_dir, "zero", dev_zero_read, dev_sink_write);
    add_dev(dev_dir, "random", dev_random_read, dev_sink_write);
    for (int d = 0; d < 4; d++) {
        if (!disk_present(d)) continue;
        char name[4] = { 'h', 'd', (char)('a' + d), 0 };
        inode_t *n = inode_new(dev_dir, name, KX_T_BLK);
        n->blkdev = d;
        n->size = disk_size(d);
        n->dev_read = dev_disk_read;
        n->dev_write = dev_disk_write;
    }
    proc_dir = inode_new(root, "proc", KX_T_DIR);
    proc_dir->mode = 0555;
    add_proc(proc_dir, "meminfo", proc_meminfo);
    add_proc(proc_dir, "uptime", proc_uptime);
    add_proc(proc_dir, "version", proc_version);
    add_proc(proc_dir, "cpuinfo", proc_cpuinfo);
    add_proc(proc_dir, "mounts", proc_mounts);
    add_proc(proc_dir, "disks", proc_disks);
    tmp_dir = inode_new(root, "tmp", KX_T_DIR);
    tmp_dir->mode = 01777;
    add_mount("initrd", "/", "ramfs", NULL, root, NULL);
    add_mount("devfs", "/dev", "devfs", NULL, dev_dir, NULL);
    add_mount("proc", "/proc", "proc", NULL, proc_dir, NULL);
    add_mount("tmpfs", "/tmp", "tmpfs", NULL, tmp_dir, NULL);
}

/* If the first disk holds an ext2 filesystem, make it the root filesystem.
 * /bin and /sbin keep coming from the boot image (so a new ISO is never
 * hidden behind stale programs); /dev, /proc and /tmp stay in memory. */
void vfs_mount_disk_root(void)
{
    if (!disk_present(0)) { kprintf("disk: no hard disk - running live from the CD (changes are not saved)\n"); return; }
    if (!ext2_probe(0)) {
        kprintf("disk: hda is not formatted - running live; run 'setup' as root to install\n");
        return;
    }
    int err;
    inode_t *r = ext2_mount(0, 0, &err);
    if (!r) { kprintf("disk: cannot mount hda (error %d) - running live\n", err); return; }
    inode_t *live = root;
    root = r;
    for (int i = 0; i < 16; i++) if (mounts[i].used && !strcmp(mounts[i].dst, "/")) mounts[i].used = 0;
    add_mount("/dev/hda", "/", "ext2", NULL, r, r->fs);

    static const char *over[] = { "bin", "sbin", "dev", "proc", "tmp" };
    for (unsigned i = 0; i < sizeof over / sizeof *over; i++) {
        inode_t *target = dir_find(live, over[i], strlen(over[i]));
        if (!target) continue;
        inode_t *mp = dir_find(r, over[i], strlen(over[i]));
        if (!mp) {
            mp = create_child(r, over[i], KX_T_DIR, &err);
            if (!mp) { kprintf("disk: cannot create /%s (error %d)\n", over[i], err); continue; }
        }
        if (mp->type != KX_T_DIR) continue;
        mp->mounted = target;
        target->covered = mp;
        if (i < 2) {
            mark_ro(target);
            char dst[16];
            ksnprintf(dst, sizeof dst, "/%s", over[i]);
            add_mount("initrd", dst, "ramfs", mp, target, NULL);
        }
    }
    struct kx_statfs st;
    ext2_statfs(r->fs, &st);
    kprintf("disk: root filesystem is ext2 on hda (%u MiB, %u MiB free)\n",
            st.blocks / 1024 * (st.bsize / 1024), st.bfree / 1024 * (st.bsize / 1024));
}

/* ---------- initrd (ustar) ---------- */

static uint32_t octal(const char *s, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n && s[i] >= '0' && s[i] <= '7'; i++) v = v * 8 + (s[i] - '0');
    return v;
}

void initrd_load(const uint8_t *tar, uint32_t len)
{
    uint32_t off = 0, nfiles = 0;
    while (off + 512 <= len) {
        const char *h = (const char *)tar + off;
        if (!h[0]) break;
        char name[256] = "/";
        if (!memcmp(h + 257, "ustar", 5) && h[345]) {
            strncpy(name + 1, h + 345, 155);
            name[156] = 0;
            uint32_t l = strlen(name);
            name[l] = '/';
            strncpy(name + l + 1, h + 0, 100);
            name[l + 101] = 0;
        } else {
            strncpy(name + 1, h, 100);
            name[101] = 0;
        }
        uint32_t size = octal(h + 124, 12);
        uint32_t mtime = octal(h + 136, 12);
        uint32_t mode = octal(h + 100, 8) & 07777;
        int uid = (int)octal(h + 108, 8), gid = (int)octal(h + 116, 8);
        char type = h[156];
        char abs[256];
        path_normalize("/", name, abs, sizeof abs);
        if (type == '5') {
            inode_t *d = mkdir_p(abs);
            if (d != root) { d->mode = mode; d->uid = uid; d->gid = gid; d->mtime = mtime; }
        } else if (type == '0' || type == 0) {
            char *slash = strrchr(abs, '/');
            *slash = 0;
            inode_t *dir = mkdir_p(abs[0] ? abs : "/");
            inode_t *f = dir_find(dir, slash + 1, strlen(slash + 1));
            if (!f) f = inode_new(dir, slash + 1, KX_T_FILE);
            if (f && size) {
                /* used in place: the initrd stays in memory for good, so the
                   kernel heap isn't spent on a second copy. cap 0 marks the
                   data as borrowed; the first write copies it. */
                f->data = (char *)(tar + off + 512);
                f->size = size;
                f->cap = 0;
            }
            if (f) { f->mtime = mtime; f->mode = mode; f->uid = uid; f->gid = gid; }
            nfiles++;
        }
        off += 512 + ((size + 511) & ~511u);
    }
    kprintf("initrd: %u files, %u KiB\n", nfiles, len / 1024);
}

/* ---------- files ---------- */

file_t *file_dup(file_t *f) { f->refs++; return f; }

void file_close(file_t *f)
{
    if (--f->refs > 0) return;
    if (f->kind == F_PIPE_R || f->kind == F_PIPE_W) {
        pipe_t *p = f->pipe;
        if (f->kind == F_PIPE_R) p->readers--; else p->writers--;
        wakeup(p);
        if (p->readers == 0 && p->writers == 0) kfree(p);
    } else if (f->ino) {
        f->ino->nopen--;
        if (f->ino->unlinked && f->ino->nopen == 0) inode_free(f->ino);
    }
    kfree(f->gbuf);
    kfree(f);
}

static int fd_alloc(void)
{
    for (int i = 0; i < NFD; i++) if (!current->fds[i]) return i;
    return -EMFILE;
}

static file_t *fd_get(int fd)
{
    if (fd < 0 || fd >= NFD) return NULL;
    return current->fds[fd];
}

int vfs_open(const char *path, int flags, file_t **out)
{
    int err;
    int acc = flags & O_ACCMODE;
    inode_t *n = vfs_lookup_err(path, &err);
    if (!n) {
        if (err != -ENOENT || !(flags & O_CREAT)) return err;
        inode_t *dir; char name[60];
        err = lookup_parent_err(path, &dir, name);
        if (err) return err;
        if (!name[0]) return -EINVAL;
        if ((err = may_modify_dir(dir, NULL))) return err;
        n = create_child(dir, name, KX_T_FILE, &err);
        if (!n) return err;
    } else {
        if ((flags & O_CREAT) && (flags & O_EXCL)) return -EEXIST;
        int want = acc == O_RDONLY ? MAY_R : acc == O_WRONLY ? MAY_W : MAY_R | MAY_W;
        if ((flags & O_TRUNC) && acc == O_RDONLY) want |= MAY_W;
        if ((err = vfs_permission(n, want))) return err;
        if ((want & MAY_W) && fs_ro(n)) return -EROFS;
    }
    if (n->type == KX_T_DIR && acc != O_RDONLY) return -EISDIR;
    if (n->gen && acc != O_RDONLY) return -EACCES;
    if ((flags & O_TRUNC) && n->type == KX_T_FILE && !n->gen && acc != O_RDONLY) {
        if (n->fs) { if ((err = ext2_truncate(n))) return err; }
        else { n->size = 0; n->mtime = now_epoch(); }
    }
    file_t *f = kzalloc(sizeof *f);
    if (!f) return -ENOMEM;
    f->kind = F_INODE;
    f->flags = flags;
    f->refs = 1;
    f->ino = n;
    n->nopen++;
    if (n->gen) {
        f->gbuf = kmalloc(4096);
        if (!f->gbuf) { file_close(f); return -ENOMEM; }
        int len = n->gen(f->gbuf, 4096);
        f->glen = len > 4095 ? 4095 : (uint32_t)len;
    }
    *out = f;
    return 0;
}

int sys_open(const char *path, int flags)
{
    if (!user_str_ok(path, 256)) return -EFAULT;
    int fd = fd_alloc();
    if (fd < 0) return fd;
    file_t *f;
    int err = vfs_open(path, flags, &f);
    if (err) return err;
    current->fds[fd] = f;
    return fd;
}

int sys_close(int fd)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    current->fds[fd] = NULL;
    file_close(f);
    return 0;
}

static int pipe_read(pipe_t *p, char *buf, uint32_t n)
{
    while (p->count == 0) {
        if (p->writers == 0) return 0;
        sleep_on(p);
        if (current->killed) return -EINTR;
    }
    uint32_t i = 0;
    while (i < n && p->count) {
        buf[i++] = p->buf[p->tail];
        p->tail = (p->tail + 1) % sizeof p->buf;
        p->count--;
    }
    wakeup(p);
    return (int)i;
}

static int pipe_write(pipe_t *p, const char *buf, uint32_t n)
{
    uint32_t i = 0;
    while (i < n) {
        if (p->readers == 0) { if (i == 0) { current->killed = SIGPIPE; return -EPIPE; } break; }
        if (p->count == sizeof p->buf) {
            wakeup(p);
            sleep_on(p);
            if (current->killed) return i ? (int)i : -EINTR;
            continue;
        }
        p->buf[p->head] = buf[i++];
        p->head = (p->head + 1) % sizeof p->buf;
        p->count++;
    }
    wakeup(p);
    return (int)i;
}

int sys_read(int fd, char *buf, uint32_t n)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_ok(buf, n)) return -EFAULT;
    if (f->kind == F_PIPE_R) return pipe_read(f->pipe, buf, n);
    if (f->kind == F_PIPE_W) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_WRONLY) return -EBADF;
    inode_t *ino = f->ino;
    if (ino->type == KX_T_DIR) return -EISDIR;
    if (ino->type == KX_T_CHR) return ino->dev_read ? ino->dev_read(ino, buf, n, f->off) : -EIO;
    int r;
    if (ino->type == KX_T_BLK) r = ino->dev_read(ino, buf, n, f->off);
    else if (ino->fs) r = ext2_read(ino, buf, n, f->off);
    else {
        const char *src = ino->gen ? f->gbuf : ino->data;
        uint32_t size = ino->gen ? f->glen : ino->size;
        if (f->off >= size) return 0;
        if (n > size - f->off) n = size - f->off;
        memcpy(buf, src + f->off, n);
        r = (int)n;
    }
    if (r > 0) f->off += r;
    return r;
}

int sys_write(int fd, const char *buf, uint32_t n)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_ok(buf, n)) return -EFAULT;
    if (f->kind == F_PIPE_W) return pipe_write(f->pipe, buf, n);
    if (f->kind == F_PIPE_R) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    inode_t *ino = f->ino;
    if (ino->type == KX_T_CHR) return ino->dev_write ? ino->dev_write(ino, buf, n, f->off) : -EIO;
    if (ino->type == KX_T_BLK) {
        int r = ino->dev_write(ino, buf, n, f->off);
        if (r > 0) f->off += r;
        return r;
    }
    if (ino->type != KX_T_FILE || ino->gen) return -EACCES;
    if (f->flags & O_APPEND) f->off = ino->size;
    uint32_t end = f->off + n;
    if (end < f->off || end > 0x7FFFFFFFu) return -EFBIG;
    if (ino->fs) {
        int r = ext2_write(ino, buf, n, f->off);
        if (r > 0) f->off += r;
        return r;
    }
    if (end > ino->cap || (!ino->cap && ino->data)) {
        uint32_t cap = ino->cap ? ino->cap : 64;
        while (cap < end || cap < ino->size) cap *= 2;
        char *nd;
        if (!ino->cap && ino->data) {        /* borrowed from the initrd: copy */
            nd = kmalloc(cap);
            if (nd) memcpy(nd, ino->data, ino->size);
        } else {
            nd = krealloc(ino->data, cap);
        }
        if (!nd) return -ENOSPC;
        ino->data = nd;
        ino->cap = cap;
    }
    if (f->off > ino->size) memset(ino->data + ino->size, 0, f->off - ino->size);
    memcpy(ino->data + f->off, buf, n);
    f->off = end;
    if (end > ino->size) ino->size = end;
    ino->mtime = now_epoch();
    return (int)n;
}

int sys_lseek(int fd, int off, int whence)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    if (f->kind != F_INODE || f->ino->type == KX_T_CHR) return -ESPIPE;
    int base;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = (int)f->off;
    else if (whence == SEEK_END) base = (int)(f->ino->gen ? f->glen : f->ino->size);
    else return -EINVAL;
    if (base + off < 0) return -EINVAL;
    f->off = base + off;
    return (int)f->off;
}

int sys_readdir(int fd, struct kx_dirent *d)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_ok(d, sizeof *d)) return -EFAULT;
    if (f->kind != F_INODE || f->ino->type != KX_T_DIR) return -ENOTDIR;
    dir_load(f->ino);
    inode_t *c = f->ino->child;
    for (uint32_t i = 0; c && i < f->off; i++) c = c->next;
    if (!c) return 0;
    f->off++;
    inode_t *t = follow(c);
    d->ino = t->ino;
    d->type = t->type;
    d->size = t->size;
    strlcpy(d->name, c->name, sizeof d->name);
    return 1;
}

static void fill_stat(inode_t *n, struct kx_stat *st)
{
    st->ino = n->ino;
    st->type = n->type;
    st->size = n->gen ? 0 : n->size;
    st->mtime = n->mtime;
    st->nlink = n->nlink;
    st->mode = n->mode;
    st->uid = n->uid;
    st->gid = n->gid;
}

int sys_stat(const char *path, struct kx_stat *st)
{
    if (!user_str_ok(path, 256) || !user_ok(st, sizeof *st)) return -EFAULT;
    int err;
    inode_t *n = vfs_lookup_err(path, &err);
    if (!n) return err;
    fill_stat(n, st);
    return 0;
}

int sys_fstat(int fd, struct kx_stat *st)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_ok(st, sizeof *st)) return -EFAULT;
    if (f->kind != F_INODE) {
        memset(st, 0, sizeof *st);
        st->type = KX_T_PIPE;
        st->size = f->pipe->count;
        return 0;
    }
    fill_stat(f->ino, st);
    return 0;
}

int sys_mkdir(const char *path)
{
    if (!user_str_ok(path, 256)) return -EFAULT;
    if (vfs_lookup(path)) return -EEXIST;
    inode_t *dir; char name[60];
    int err = lookup_parent_err(path, &dir, name);
    if (err) return err;
    if (!name[0]) return -EEXIST;
    if ((err = may_modify_dir(dir, NULL))) return err;
    return create_child(dir, name, KX_T_DIR, &err) ? 0 : err;
}

static int is_protected(inode_t *n)
{
    return n == root || n->type == KX_T_CHR || n->type == KX_T_BLK || n->gen ||
           n->mounted || n->covered || n == dev_dir || n == proc_dir || n == tmp_dir;
}

static int remove_inode(inode_t *n)
{
    if (n->fs) {
        int e = ext2_remove(n->parent, n);
        if (e) return e;
    }
    detach(n);
    if (n->nopen) n->unlinked = 1;
    else inode_free(n);
    return 0;
}

int sys_unlink(const char *path)
{
    if (!user_str_ok(path, 256)) return -EFAULT;
    int err;
    inode_t *n = vfs_lookup_err(path, &err);
    if (!n) return err;
    if (n->type == KX_T_DIR) return -EISDIR;
    if (is_protected(n)) return -EPERM;
    if ((err = may_modify_dir(n->parent, n))) return err;
    return remove_inode(n);
}

int sys_rmdir(const char *path)
{
    if (!user_str_ok(path, 256)) return -EFAULT;
    int err;
    inode_t *n = vfs_lookup_err(path, &err);
    if (!n) return err;
    if (n->type != KX_T_DIR) return -ENOTDIR;
    if (is_protected(n)) return -EBUSY;
    if ((err = may_modify_dir(n->parent, n))) return err;
    dir_load(n);
    if (n->child) return -ENOTEMPTY;
    return remove_inode(n);
}

int sys_rename(const char *from, const char *to)
{
    if (!user_str_ok(from, 256) || !user_str_ok(to, 256)) return -EFAULT;
    int err;
    inode_t *n = vfs_lookup_err(from, &err);
    if (!n) return err;
    if (is_protected(n)) return -EBUSY;
    if ((err = may_modify_dir(n->parent, n))) return err;
    inode_t *dir; char name[60];
    err = lookup_parent_err(to, &dir, name);
    if (err) return err;
    if ((err = may_modify_dir(dir, NULL))) return err;
    if (dir->fs != n->fs) return -EXDEV;
    for (inode_t *a = dir; ; a = a->parent) {   /* no moving a dir into itself */
        if (a == n) return -EINVAL;
        if (a == root || a->parent == a) break;
    }
    inode_t *existing = dir_find(dir, name, strlen(name));
    if (existing == n) return 0;
    if (existing) {
        if (is_protected(existing)) return -EBUSY;
        if (existing->type == KX_T_DIR) {
            if (n->type != KX_T_DIR) return -EISDIR;
            dir_load(existing);
            if (existing->child) return -ENOTEMPTY;
        } else if (n->type == KX_T_DIR) return -ENOTDIR;
        if ((err = may_modify_dir(dir, existing))) return err;
        if ((err = remove_inode(existing))) return err;
    }
    if (n->fs && (err = ext2_rename(n->parent, n, dir, name))) return err;
    detach(n);
    strlcpy(n->name, name, sizeof n->name);
    attach(dir, n);
    return 0;
}

int sys_chdir(const char *path)
{
    if (!user_str_ok(path, 256)) return -EFAULT;
    char abs[256];
    int err = path_normalize(current->cwd, path, abs, sizeof abs);
    if (err) return err;
    inode_t *n = lookup_abs_err(abs, &err);
    if (!n) return err;
    if (n->type != KX_T_DIR) return -ENOTDIR;
    if ((err = vfs_permission(n, MAY_X))) return err;
    strlcpy(current->cwd, abs, sizeof current->cwd);
    return 0;
}

int sys_getcwd(char *buf, uint32_t n)
{
    if (!user_ok(buf, n)) return -EFAULT;
    uint32_t len = strlen(current->cwd) + 1;
    if (len > n) return -ERANGE;
    memcpy(buf, current->cwd, len);
    return (int)len;
}

int sys_pipe(int *fds)
{
    if (!user_ok(fds, 8)) return -EFAULT;
    int r = fd_alloc();
    if (r < 0) return r;
    current->fds[r] = (file_t *)1;   /* reserve */
    int w = fd_alloc();
    current->fds[r] = NULL;
    if (w < 0) return w;
    pipe_t *p = kzalloc(sizeof *p);
    file_t *fr = kzalloc(sizeof *fr), *fw = kzalloc(sizeof *fw);
    if (!p || !fr || !fw) { kfree(p); kfree(fr); kfree(fw); return -ENOMEM; }
    p->readers = p->writers = 1;
    fr->kind = F_PIPE_R; fr->refs = 1; fr->pipe = p; fr->flags = O_RDONLY;
    fw->kind = F_PIPE_W; fw->refs = 1; fw->pipe = p; fw->flags = O_WRONLY;
    current->fds[r] = fr;
    current->fds[w] = fw;
    fds[0] = r;
    fds[1] = w;
    return 0;
}

int sys_dup(int fd)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    int n = fd_alloc();
    if (n < 0) return n;
    current->fds[n] = file_dup(f);
    return n;
}

int sys_dup2(int fd, int nfd)
{
    file_t *f = fd_get(fd);
    if (!f) return -EBADF;
    if (nfd < 0 || nfd >= NFD) return -EBADF;
    if (fd == nfd) return nfd;
    if (current->fds[nfd]) file_close(current->fds[nfd]);
    current->fds[nfd] = file_dup(f);
    return nfd;
}

int sys_chmod(const char *path, uint32_t mode)
{
    if (!user_str_ok(path, 256)) return -EFAULT;
    int err;
    inode_t *n = vfs_lookup_err(path, &err);
    if (!n) return err;
    if (current->euid != 0 && current->euid != n->uid) return -EPERM;
    if (n->type == KX_T_CHR || n->type == KX_T_BLK || n->gen) return -EPERM;
    if (fs_ro(n)) return -EROFS;
    n->mode = mode & 07777;
    return n->fs ? ext2_sync_meta(n) : 0;
}

int sys_chown(const char *path, int uid, int gid)
{
    if (!user_str_ok(path, 256)) return -EFAULT;
    int err;
    inode_t *n = vfs_lookup_err(path, &err);
    if (!n) return err;
    if (current->euid != 0) return -EPERM;
    if (n->type == KX_T_CHR || n->type == KX_T_BLK || n->gen) return -EPERM;
    if (fs_ro(n)) return -EROFS;
    if (uid >= 0) n->uid = uid;
    if (gid >= 0) n->gid = gid;
    n->mode &= ~(uint32_t)(S_ISUID | S_ISGID);   /* like Linux: chown drops setuid */
    return n->fs ? ext2_sync_meta(n) : 0;
}

/* ---------- mount / umount / statfs ---------- */

int sys_mount(const char *src, const char *dst, int flags)
{
    if (!user_str_ok(src, 256) || !user_str_ok(dst, 256)) return -EFAULT;
    if (current->euid != 0) return -EPERM;
    int err;
    inode_t *dev = vfs_lookup_err(src, &err);
    if (!dev) return err;
    if (dev->type != KX_T_BLK) return -ENOTTY;
    for (int i = 0; i < 16; i++)
        if (mounts[i].used && mounts[i].fs && !strcmp(mounts[i].src + 5, dev->name)) return -EBUSY;
    char abs[256];
    if ((err = path_normalize(current->cwd, dst, abs, sizeof abs))) return err;
    inode_t *mp = lookup_abs_err(abs, &err);
    if (!mp) return err;
    if (mp->type != KX_T_DIR) return -ENOTDIR;
    if (mp->covered || mp == root) return -EBUSY;
    inode_t *r = ext2_mount(dev->blkdev, flags & MNT_RDONLY, &err);
    if (!r) return err;
    strlcpy(r->name, mp->name, sizeof r->name);
    r->parent = mp->parent;
    r->covered = mp;
    mp->mounted = r;
    char srcname[32];
    ksnprintf(srcname, sizeof srcname, "/dev/%s", dev->name);
    add_mount(srcname, abs, "ext2", mp, r, r->fs);
    return 0;
}

int sys_umount(const char *dst)
{
    if (!user_str_ok(dst, 256)) return -EFAULT;
    if (current->euid != 0) return -EPERM;
    char abs[256];
    int err = path_normalize(current->cwd, dst, abs, sizeof abs);
    if (err) return err;
    mount_t *m = NULL;
    for (int i = 0; i < 16; i++)
        if (mounts[i].used && mounts[i].mp && !strcmp(mounts[i].dst, abs)) m = &mounts[i];
    if (!m) return -EINVAL;
    if (!m->fs) return -EBUSY;          /* the built-in overlays stay */
    uint32_t l = strlen(abs);
    for (int i = 1; i < NPROC; i++) {
        proc_t *p = &procs[i];
        if (p->state == P_UNUSED) continue;
        if (!strncmp(p->cwd, abs, l) && (p->cwd[l] == 0 || p->cwd[l] == '/')) return -EBUSY;
        for (int k = 0; k < NFD; k++)
            if (p->fds[k] && p->fds[k]->kind == F_INODE && p->fds[k]->ino->fs == m->fs) return -EBUSY;
    }
    m->mp->mounted = NULL;
    m->root->covered = NULL;
    ext2_unmount(m->fs);
    m->used = 0;
    return 0;
}

int sys_statfs(const char *path, struct kx_statfs *st)
{
    if (!user_str_ok(path, 256) || !user_ok(st, sizeof *st)) return -EFAULT;
    char abs[256];
    int err = path_normalize(current->cwd, path, abs, sizeof abs);
    if (err) return err;
    inode_t *n = lookup_abs_err(abs, &err);
    if (!n) return err;
    memset(st, 0, sizeof *st);
    mount_t *m = mount_for(abs);
    if (n->fs) {
        ext2_statfs(n->fs, st);
        for (int i = 0; i < 16; i++)
            if (mounts[i].used && mounts[i].fs == n->fs) strlcpy(st->source, mounts[i].src, sizeof st->source);
    } else {
        strlcpy(st->fstype, m ? m->type : "ramfs", sizeof st->fstype);
        strlcpy(st->source, m ? m->src : "none", sizeof st->source);
        st->bsize = 1024;
        st->blocks = heap_total() / 1024;
        st->bfree = (heap_total() - heap_used()) / 1024;
    }
    return 0;
}
