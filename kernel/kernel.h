/* Kitun-ix kernel: common definitions. */
#ifndef KERNEL_H
#define KERNEL_H

#include <stdarg.h>
#include <kx/abi.h>

typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
typedef signed char        int8_t;
typedef short              int16_t;
typedef int                int32_t;
typedef unsigned int       size_t;
typedef unsigned int       uintptr_t;
#define NULL ((void *)0)

#define KX_SYSNAME "Kitun-ix"
#define KX_RELEASE "0.1.0"
#define KX_MACHINE "i686"

/* ---- memory layout ---- */
#define PAGE_SIZE       4096
#define KERNEL_MAP_TOP  0x40000000u   /* 0..1 GiB identity-mapped, supervisor only */
#define USER_BASE       0x40000000u
#define USER_TOP        0xC0000000u
#define USER_STACK_TOP  USER_TOP
#define USER_STACK_INIT (16 * PAGE_SIZE)
#define USER_STACK_MAX  (8u * 1024 * 1024)

#define PG_PRESENT 0x001
#define PG_WRITE   0x002
#define PG_USER    0x004
#define PG_PS      0x080
#define PG_GLOBAL  0x100

/* ---- port I/O ---- */
static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" :: "a"(v), "Nd"(p)); }
static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void io_wait(void) { outb(0x80, 0); }
static inline void cli(void) { __asm__ volatile("cli"); }
static inline void sti(void) { __asm__ volatile("sti"); }
static inline void write_cr3(uint32_t v) { __asm__ volatile("mov %0,%%cr3" :: "r"(v) : "memory"); }
static inline uint32_t read_cr2(void) { uint32_t v; __asm__ volatile("mov %%cr2,%0" : "=r"(v)); return v; }
static inline void invlpg(uint32_t a) { __asm__ volatile("invlpg (%0)" :: "r"(a) : "memory"); }

/* ---- interrupt frame (matches isr.S) ---- */
typedef struct regs {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags, useresp, ss;
} regs_t;

/* ---- multiboot info (subset) ---- */
typedef struct mb_info {
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline;
    uint32_t mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr;
} __attribute__((packed)) mb_info_t;

typedef struct mb_mmap {
    uint32_t size;
    uint32_t base_lo, base_hi, len_lo, len_hi;
    uint32_t type;
} __attribute__((packed)) mb_mmap_t;

/* ---- lib.c ---- */
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *d, const char *s);
char *strncpy(char *d, const char *s, size_t n);
void strlcpy(char *d, const char *s, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
int kx_vsnprintf(char *buf, unsigned size, const char *fmt, va_list ap);
int ksnprintf(char *buf, unsigned size, const char *fmt, ...);
void kprintf(const char *fmt, ...);
void panic(const char *fmt, ...) __attribute__((noreturn));

/* ---- console.c ---- */
void console_init(void);
void console_putc(char c);
void console_write(const char *s, size_t n);
void serial_init(void);
void serial_irq(void);
extern int console_rows, console_cols;

/* ---- gdt.c / idt.c ---- */
void gdt_init(void);
void tss_set_esp0(uint32_t esp0);
void idt_init(void);
typedef void (*irq_handler_t)(regs_t *r);
void irq_install(int irq, irq_handler_t h);

/* ---- timer.c ---- */
extern volatile uint32_t ticks;    /* 100 Hz */
#define HZ 100
void timer_init(void);
uint32_t rtc_time(void);           /* seconds since the epoch, from CMOS */
extern uint32_t boot_epoch;
uint32_t now_epoch(void);

/* ---- keyboard.c / tty.c ---- */
void keyboard_init(void);
void tty_input(char c);
void tty_input_str(const char *s);
int tty_read(char *buf, uint32_t n);
int tty_write(const char *buf, uint32_t n);
extern int tty_fg_pgrp;
extern int tty_mode;

/* ---- mm.c ---- */
void pmm_init(mb_info_t *mb, uint32_t reserved_end);
uint32_t pmm_alloc(void);          /* zeroed 4 KiB frame, 0 on OOM */
void pmm_free(uint32_t pa);
uint32_t pmm_free_kb(void);
uint32_t pmm_total_kb(void);
void paging_init(void);
extern uint32_t *kernel_pd;
uint32_t *pd_create(void);
uint32_t *pd_clone(uint32_t *src);
void pd_free_user(uint32_t *pd);
void pd_destroy(uint32_t *pd);
int map_user_page(uint32_t *pd, uint32_t va);  /* allocate+map if absent */
uint32_t virt_to_phys(uint32_t *pd, uint32_t va);
int copy_to_pd(uint32_t *pd, uint32_t va, const void *src, uint32_t n);
uint32_t pd_user_pages(uint32_t *pd);

/* ---- heap.c ---- */
void heap_init(uint32_t start, uint32_t size);
void *kmalloc(size_t n);
void *kzalloc(size_t n);
void *krealloc(void *p, size_t n);
void kfree(void *p);
uint32_t heap_used(void);
uint32_t heap_total(void);

/* ---- proc.c ---- */
#define NPROC   64
#define NFD     32
#define KSTACK_SIZE 16384

enum { P_UNUSED = 0, P_EMBRYO, P_RUNNABLE, P_SLEEPING, P_ZOMBIE };

struct file;
typedef struct proc {
    int pid, ppid, pgid;
    int uid, euid, gid, egid;
    int state;
    uint32_t kesp;
    uint8_t *kstack;
    uint32_t *pd;
    regs_t *tf;
    uint32_t brk, brk_base;
    struct file *fds[NFD];
    char cwd[256];
    char name[32];
    int exit_status;       /* waitpid() encoding */
    int killed;            /* pending fatal signal, 0 = none */
    uint32_t sig_ignore;   /* bitmask of ignored signals */
    void *chan;            /* sleep channel */
    uint32_t cpu_ticks;
} proc_t;

extern proc_t procs[NPROC];
extern proc_t *current;
void sched_init(void);
void schedule(void);
void sleep_on(void *chan);
void wakeup(void *chan);
void idle_loop(void) __attribute__((noreturn));
proc_t *proc_find(int pid);
int proc_spawn_init(const char *path);
void do_exit(int status) __attribute__((noreturn));
int sys_fork(void);
int sys_waitpid(int pid, int *status, int options);
int sys_kill(int pid, int sig);
int sys_execve(const char *path, char *const argv[], char *const envp[]);
int sys_sbrk(int incr);
int sys_sleepms(uint32_t ms);
int sys_procinfo(int idx, struct kx_procinfo *pi);
int user_ok(const void *p, uint32_t len);
int user_str_ok(const char *s, uint32_t max);
int stack_grow(uint32_t addr);
extern void switch_context(uint32_t *old_esp, uint32_t new_esp);
extern void isr_return(void);

/* ---- syscall.c ---- */
void syscall_dispatch(regs_t *r);

/* ---- vfs.c ---- */
typedef struct inode {
    char name[60];
    int type;
    uint32_t ino;
    uint32_t size, cap;
    char *data;
    uint32_t mtime;
    uint32_t mode;           /* permission bits (07777) */
    int uid, gid;
    uint32_t nlink;
    struct ext2fs *fs;       /* NULL: lives only in memory (ramfs/dev/proc) */
    uint32_t dino;           /* on-disk inode number */
    int loaded;              /* directory entries read from disk */
    int rofs;                /* part of a read-only tree (the CD's /bin when / is on disk) */
    int blkdev;              /* KX_T_BLK: ATA device index */
    struct inode *mounted;   /* mount point: lookups continue here */
    struct inode *covered;   /* root of a mount: the mount point it hides */
    int nopen;
    int unlinked;
    struct inode *parent, *child, *next;
    int (*dev_read)(struct inode *, char *, uint32_t, uint32_t);
    int (*dev_write)(struct inode *, const char *, uint32_t, uint32_t);
    int (*gen)(char *, int);
} inode_t;

typedef struct pipe {
    char buf[4096];
    uint32_t head, tail, count;
    int readers, writers;
} pipe_t;

enum { F_INODE = 1, F_PIPE_R, F_PIPE_W };

typedef struct file {
    int kind;
    int flags;
    int refs;
    uint32_t off;
    inode_t *ino;
    pipe_t *pipe;
    char *gbuf;
    uint32_t glen;
} file_t;

void vfs_init(void);
void initrd_load(const uint8_t *tar, uint32_t len);
inode_t *vfs_lookup(const char *path);   /* path relative to current->cwd */
int path_normalize(const char *cwd, const char *path, char *out, uint32_t outsz);
file_t *file_dup(file_t *f);
void file_close(file_t *f);
int vfs_open(const char *path, int flags, file_t **out);
int sys_open(const char *path, int flags);
int sys_close(int fd);
int sys_read(int fd, char *buf, uint32_t n);
int sys_write(int fd, const char *buf, uint32_t n);
int sys_lseek(int fd, int off, int whence);
int sys_readdir(int fd, struct kx_dirent *d);
int sys_stat(const char *path, struct kx_stat *st);
int sys_fstat(int fd, struct kx_stat *st);
int sys_mkdir(const char *path);
int sys_unlink(const char *path);
int sys_rmdir(const char *path);
int sys_rename(const char *from, const char *to);
int sys_chdir(const char *path);
int sys_getcwd(char *buf, uint32_t n);
int sys_pipe(int *fds);
int sys_dup(int fd);
int sys_dup2(int fd, int nfd);
int sys_chmod(const char *path, uint32_t mode);
int sys_chown(const char *path, int uid, int gid);
#define MAY_X 1
#define MAY_W 2
#define MAY_R 4
int vfs_permission(inode_t *n, int want);
inode_t *vfs_lookup_err(const char *path, int *err);
void kill_internal(int pid, int sig);
inode_t *vfs_new_child(inode_t *parent, const char *name, int type);
int vfs_read_inode(inode_t *n, char *buf, uint32_t len, uint32_t off);
void vfs_mount_disk_root(void);
int sys_mount(const char *src, const char *dst, int flags);
int sys_umount(const char *dst);
int sys_statfs(const char *path, struct kx_statfs *st);

/* ---- ata.c ---- */
void ata_init(void);
void ata_flush(void);
int disk_read(int dev, uint32_t off, void *buf, uint32_t n);
int disk_write(int dev, uint32_t off, const void *buf, uint32_t n);
uint32_t disk_size(int dev);
int disk_present(int dev);
const char *disk_model(int dev);

/* ---- ext2.c ---- */
struct ext2fs;
int ext2_probe(int dev);
inode_t *ext2_mount(int dev, int ro, int *err);
void ext2_unmount(struct ext2fs *fs);
int ext2_is_ro(struct ext2fs *fs);
int ext2_load_dir(inode_t *dir);
int ext2_read(inode_t *n, char *buf, uint32_t len, uint32_t off);
int ext2_write(inode_t *n, const char *buf, uint32_t len, uint32_t off);
int ext2_truncate(inode_t *n);
int ext2_create(inode_t *dir, inode_t *n);
int ext2_remove(inode_t *dir, inode_t *n);
void ext2_release(inode_t *n);
int ext2_rename(inode_t *odir, inode_t *n, inode_t *ndir, const char *newname);
int ext2_sync_meta(inode_t *n);
void ext2_statfs(struct ext2fs *fs, struct kx_statfs *st);

/* ---- system ---- */
void sys_reboot(int cmd);
void cpu_brand(char *out, int n);

#endif
