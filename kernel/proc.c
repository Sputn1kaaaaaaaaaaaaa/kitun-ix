/* Processes: scheduler, fork, exec (ELF32), exit, wait, kill, sleep. */
#include "kernel.h"

proc_t procs[NPROC];
proc_t *current;
static int next_pid = 1;

/* ---------- scheduler ---------- */

void sched_init(void)
{
    memset(procs, 0, sizeof procs);
    proc_t *idle = &procs[0];
    idle->pid = 0;
    idle->state = P_RUNNABLE;
    idle->pd = kernel_pd;
    strcpy(idle->name, "idle");
    strcpy(idle->cwd, "/");
    current = idle;
}

void schedule(void)
{
    proc_t *prev = current, *next = NULL;
    int start = (int)(prev - procs);
    for (int i = 1; i <= NPROC; i++) {
        proc_t *p = &procs[(start + i) % NPROC];
        if (p != &procs[0] && p->state == P_RUNNABLE) { next = p; break; }
    }
    if (!next) next = &procs[0];
    if (next == prev) return;
    current = next;
    if (next->kstack) tss_set_esp0((uint32_t)next->kstack + KSTACK_SIZE);
    write_cr3((uint32_t)next->pd);
    switch_context(&prev->kesp, next->kesp);
}

void sleep_on(void *chan)
{
    current->chan = chan;
    current->state = P_SLEEPING;
    schedule();
    current->chan = NULL;
}

void wakeup(void *chan)
{
    for (int i = 1; i < NPROC; i++)
        if (procs[i].state == P_SLEEPING && procs[i].chan == chan)
            procs[i].state = P_RUNNABLE;
}

void idle_loop(void)
{
    for (;;) {
        schedule();
        __asm__ volatile("sti; hlt; cli");
    }
}

proc_t *proc_find(int pid)
{
    for (int i = 1; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && procs[i].pid == pid) return &procs[i];
    return NULL;
}

static proc_t *proc_alloc(void)
{
    for (int i = 1; i < NPROC; i++) {
        if (procs[i].state != P_UNUSED) continue;
        proc_t *p = &procs[i];
        memset(p, 0, sizeof *p);
        p->kstack = kmalloc(KSTACK_SIZE);
        if (!p->kstack) return NULL;
        p->pid = next_pid++;
        p->state = P_EMBRYO;
        return p;
    }
    return NULL;
}

static void proc_release(proc_t *p)
{
    kfree(p->kstack);
    pd_destroy(p->pd);
    memset(p, 0, sizeof *p);
    p->state = P_UNUSED;
}

/* Build a kernel stack that "returns" to user mode through isr_return. */
static void setup_kstack(proc_t *p, const regs_t *frame)
{
    uint32_t *sp = (uint32_t *)(p->kstack + KSTACK_SIZE);
    sp = (uint32_t *)((uint8_t *)sp - sizeof(regs_t));
    p->tf = (regs_t *)sp;
    *p->tf = *frame;
    *--sp = (uint32_t)isr_return;
    *--sp = 0; *--sp = 0; *--sp = 0; *--sp = 0;   /* ebp ebx esi edi */
    p->kesp = (uint32_t)sp;
}

/* ---------- user memory checks ---------- */

int stack_grow(uint32_t addr)
{
    if (!current || current->pid == 0) return 0;
    if (addr >= USER_STACK_TOP || addr < USER_STACK_TOP - USER_STACK_MAX) return 0;
    if (addr < current->brk) return 0;
    return map_user_page(current->pd, addr) == 0;
}

int user_ok(const void *p, uint32_t len)
{
    uint32_t a = (uint32_t)p;
    if (a < USER_BASE || a >= USER_TOP || a + len < a || a + len > USER_TOP) return 0;
    if (len == 0) return 1;
    for (uint32_t pg = a & ~0xFFFu; pg < a + len; pg += PAGE_SIZE) {
        if (!virt_to_phys(current->pd, pg) && !stack_grow(pg)) return 0;
        if (pg + PAGE_SIZE < pg) break;
    }
    return 1;
}

int user_str_ok(const char *s, uint32_t max)
{
    uint32_t a = (uint32_t)s;
    for (uint32_t i = 0; i < max; i++, a++) {
        if (a < USER_BASE || a >= USER_TOP) return 0;
        if ((i == 0 || (a & 0xFFF) == 0) && !virt_to_phys(current->pd, a)) return 0;
        if (*(const char *)a == 0) return 1;
    }
    return 0;
}

/* ---------- ELF loading ---------- */

typedef struct {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed)) elf_hdr_t;

typedef struct {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
} __attribute__((packed)) elf_phdr_t;

#define MAX_ARGS 64
#define ARG_SPACE 8192

/* Load an ELF image into a fresh address space and build its initial stack. */
static int load_program(const char *path, char **argv, int argc, int envc, uint32_t **out_pd,
                        uint32_t *out_entry, uint32_t *out_sp, uint32_t *out_brk,
                        inode_t **out_ino)
{
    int lerr;
    inode_t *ino = vfs_lookup_err(path, &lerr);
    if (!ino) return lerr;
    if (ino->type == KX_T_DIR) return -EISDIR;
    if (ino->type != KX_T_FILE || ino->gen) return -EACCES;
    if (vfs_permission(ino, MAY_X)) return -EACCES;
    if (ino->size < sizeof(elf_hdr_t)) return -ENOEXEC;
    /* in-memory files are used in place; files on disk are read in whole */
    uint8_t *copy = NULL;
    const uint8_t *img = (const uint8_t *)ino->data;
    if (ino->fs) {
        if (ino->size > (16u << 20)) return -ENOMEM;
        copy = kmalloc(ino->size);
        if (!copy) return -ENOMEM;
        if (vfs_read_inode(ino, (char *)copy, ino->size, 0) != (int)ino->size) { kfree(copy); return -EIO; }
        img = copy;
    }
    const elf_hdr_t *eh = (const elf_hdr_t *)img;
    if (memcmp(eh->ident, "\x7f" "ELF", 4) || eh->ident[4] != 1 || eh->ident[5] != 1 ||
        eh->type != 2 || eh->machine != 3 ||
        eh->phoff + (uint32_t)eh->phnum * sizeof(elf_phdr_t) > ino->size) {
        kfree(copy);
        return -ENOEXEC;
    }

    uint32_t *pd = pd_create();
    if (!pd) { kfree(copy); return -ENOMEM; }
    uint32_t brk = USER_BASE;
    int err = 0;
    for (int i = 0; i < eh->phnum; i++) {
        const elf_phdr_t *ph = (const elf_phdr_t *)(img + eh->phoff + i * sizeof(elf_phdr_t));
        if (ph->type != 1 || ph->memsz == 0) continue;
        if (ph->vaddr < USER_BASE || ph->vaddr + ph->memsz > USER_STACK_TOP - USER_STACK_MAX ||
            ph->vaddr + ph->memsz < ph->vaddr || ph->filesz > ph->memsz ||
            ph->offset + ph->filesz > ino->size) { err = -ENOEXEC; goto fail; }
        for (uint32_t va = ph->vaddr & ~0xFFFu; va < ph->vaddr + ph->memsz; va += PAGE_SIZE)
            if ((err = map_user_page(pd, va)) < 0) goto fail;
        if ((err = copy_to_pd(pd, ph->vaddr, img + ph->offset, ph->filesz)) < 0) goto fail;
        uint32_t end = (ph->vaddr + ph->memsz + PAGE_SIZE - 1) & ~0xFFFu;
        if (end > brk) brk = end;
    }

    /* Stack */
    for (uint32_t va = USER_STACK_TOP - USER_STACK_INIT; va < USER_STACK_TOP; va += PAGE_SIZE)
        if ((err = map_user_page(pd, va)) < 0) goto fail;

    /* Layout (top down): strings | envp[] NULL | argv[] NULL | envp | argv | argc */
    uint32_t sp = USER_STACK_TOP;
    uint32_t uptr[2 * MAX_ARGS + 2];
    int total = argc + envc;
    for (int i = total - 1; i >= 0; i--) {
        uint32_t len = strlen(argv[i]) + 1;
        sp -= len;
        copy_to_pd(pd, sp, argv[i], len);
        uptr[i] = sp;
    }
    sp &= ~15u;
    uint32_t zero = 0;
    sp -= 4; copy_to_pd(pd, sp, &zero, 4);               /* envp NULL */
    sp -= envc * 4;
    copy_to_pd(pd, sp, uptr + argc, envc * 4);
    uint32_t envp_addr = sp;
    sp -= 4; copy_to_pd(pd, sp, &zero, 4);               /* argv NULL */
    sp -= argc * 4;
    copy_to_pd(pd, sp, uptr, argc * 4);
    uint32_t argv_addr = sp;
    uint32_t head[3] = { (uint32_t)argc, argv_addr, envp_addr };
    sp -= 12;
    copy_to_pd(pd, sp, head, 12);

    *out_pd = pd;
    *out_entry = eh->entry;
    *out_sp = sp;
    *out_brk = brk;
    if (out_ino) *out_ino = ino;
    kfree(copy);
    return 0;
fail:
    pd_destroy(pd);
    kfree(copy);
    return err;
}

static void user_frame(regs_t *f, uint32_t entry, uint32_t sp)
{
    memset(f, 0, sizeof *f);
    f->cs = 0x1B;
    f->ds = f->es = f->fs = f->gs = f->ss = 0x23;
    f->eflags = 0x202;
    f->eip = entry;
    f->useresp = sp;
}

static const char *basename_of(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

int proc_spawn_init(const char *path)
{
    proc_t *p = proc_alloc();
    if (!p) return -ENOMEM;
    strcpy(p->cwd, "/");
    char *argv[1] = { (char *)path };
    uint32_t *pd, entry, sp, brk;
    proc_t *saved = current;
    current = p;    /* vfs_lookup resolves relative to current->cwd */
    int err = load_program(path, argv, 1, 0, &pd, &entry, &sp, &brk, NULL);
    current = saved;
    if (err < 0) { proc_release(p); return err; }
    p->pd = pd;
    p->brk = p->brk_base = brk;
    p->ppid = 0;
    p->pgid = p->pid;
    strlcpy(p->name, basename_of(path), sizeof p->name);
    regs_t f;
    user_frame(&f, entry, sp);
    setup_kstack(p, &f);
    /* stdin/stdout/stderr on the console */
    file_t *con;
    if (vfs_open("/dev/console", O_RDWR, &con) == 0) {
        p->fds[0] = con;
        p->fds[1] = file_dup(con);
        p->fds[2] = file_dup(con);
    }
    p->state = P_RUNNABLE;
    return p->pid;
}

int sys_execve(const char *upath, char *const uargv[], char *const uenvp[])
{
    if (!user_str_ok(upath, 256)) return -EFAULT;
    char path[256];
    strlcpy(path, upath, sizeof path);

    /* Copy arguments into the kernel before the old image disappears. */
    char *buf = kmalloc(ARG_SPACE);
    char **argv = kmalloc(sizeof(char *) * (2 * MAX_ARGS + 2));
    if (!buf || !argv) { kfree(buf); kfree(argv); return -ENOMEM; }
    int argc = 0, err = 0;
    uint32_t used = 0;
    if (uargv) {
        for (;; argc++) {
            if (!user_ok(&uargv[argc], 4)) { err = -EFAULT; goto out; }
            const char *a = uargv[argc];
            if (!a) break;
            if (argc >= MAX_ARGS) { err = -E2BIG; goto out; }
            if (!user_str_ok(a, ARG_SPACE)) { err = -EFAULT; goto out; }
            uint32_t len = strlen(a) + 1;
            if (used + len > ARG_SPACE) { err = -E2BIG; goto out; }
            memcpy(buf + used, a, len);
            argv[argc] = buf + used;
            used += len;
        }
    }
    if (argc == 0) { argv[0] = path; argc = 1; }
    int envc = 0;
    if (uenvp) {
        for (;; envc++) {
            if (!user_ok(&uenvp[envc], 4)) { err = -EFAULT; goto out; }
            const char *a = uenvp[envc];
            if (!a) break;
            if (envc >= MAX_ARGS) { err = -E2BIG; goto out; }
            if (!user_str_ok(a, ARG_SPACE)) { err = -EFAULT; goto out; }
            uint32_t len = strlen(a) + 1;
            if (used + len > ARG_SPACE) { err = -E2BIG; goto out; }
            memcpy(buf + used, a, len);
            argv[argc + envc] = buf + used;
            used += len;
        }
    }

    uint32_t *pd, entry, sp, brk;
    inode_t *ino;
    err = load_program(path, argv, argc, envc, &pd, &entry, &sp, &brk, &ino);
    if (err < 0) goto out;
    /* set-user-ID / set-group-ID programs run with the file owner's rights */
    if (ino->mode & S_ISUID) current->euid = ino->uid;
    if (ino->mode & S_ISGID) current->egid = ino->gid;

    uint32_t *old = current->pd;
    current->pd = pd;
    write_cr3((uint32_t)pd);
    pd_destroy(old);
    current->brk = current->brk_base = brk;
    strlcpy(current->name, basename_of(path), sizeof current->name);
    user_frame(current->tf, entry, sp);
out:
    kfree(buf);
    kfree(argv);
    return err;
}

/* ---------- fork / exit / wait / kill ---------- */

int sys_fork(void)
{
    proc_t *c = proc_alloc();
    if (!c) return -EAGAIN;
    c->pd = pd_clone(current->pd);
    if (!c->pd) { proc_release(c); return -ENOMEM; }
    c->ppid = current->pid;
    c->pgid = current->pgid;
    c->uid = current->uid; c->euid = current->euid;
    c->gid = current->gid; c->egid = current->egid;
    c->brk = current->brk;
    c->brk_base = current->brk_base;
    c->sig_ignore = current->sig_ignore;
    memcpy(c->cwd, current->cwd, sizeof c->cwd);
    memcpy(c->name, current->name, sizeof c->name);
    for (int i = 0; i < NFD; i++)
        if (current->fds[i]) c->fds[i] = file_dup(current->fds[i]);
    setup_kstack(c, current->tf);
    c->tf->eax = 0;
    c->state = P_RUNNABLE;
    return c->pid;
}

void do_exit(int status)
{
    proc_t *p = current;
    if (p->pid == 1) panic("init exited (status %d)", status);
    for (int i = 0; i < NFD; i++)
        if (p->fds[i]) { file_close(p->fds[i]); p->fds[i] = NULL; }
    pd_free_user(p->pd);

    proc_t *init = proc_find(1);
    for (int i = 1; i < NPROC; i++) {
        if (procs[i].state != P_UNUSED && procs[i].ppid == p->pid) {
            procs[i].ppid = 1;
            if (procs[i].state == P_ZOMBIE && init) wakeup(init);
        }
    }
    p->exit_status = status;
    p->state = P_ZOMBIE;
    proc_t *parent = proc_find(p->ppid);
    if (parent) wakeup(parent);
    else if (init) wakeup(init);
    schedule();
    panic("zombie scheduled");
}

int sys_waitpid(int pid, int *status, int options)
{
    if (status && !user_ok(status, 4)) return -EFAULT;
    for (;;) {
        int have = 0;
        for (int i = 1; i < NPROC; i++) {
            proc_t *p = &procs[i];
            if (p->state == P_UNUSED || p->ppid != current->pid || p == current) continue;
            if (pid > 0 && p->pid != pid) continue;
            if (pid < -1 && p->pgid != -pid) continue;
            have = 1;
            if (p->state == P_ZOMBIE) {
                int r = p->pid;
                if (status) *status = p->exit_status;
                proc_release(p);
                return r;
            }
        }
        if (!have) return -ECHILD;
        if (options & WNOHANG) return 0;
        sleep_on(current);
        if (current->killed) return -EINTR;
    }
}

static void signal_proc(proc_t *p, int sig)
{
    if (sig <= 0 || sig >= NSIG) return;
    if (p->pid == 1 && sig != SIGKILL) return;
    if (p->pid == 1) return;                 /* init is immortal */
    if (sig != SIGKILL && (p->sig_ignore & (1u << sig))) return;
    if (p->state == P_ZOMBIE) return;
    p->killed = sig;
    if (p->state == P_SLEEPING) p->state = P_RUNNABLE;
}

static int may_signal(proc_t *p)
{
    return current->euid == 0 || current->uid == p->uid || current->euid == p->uid;
}

/* Signal from the kernel itself (e.g. ^C on the tty): no permission check. */
void kill_internal(int pid, int sig)
{
    for (int i = 1; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && (pid > 0 ? procs[i].pid == pid : procs[i].pgid == -pid))
            signal_proc(&procs[i], sig);
}

int sys_kill(int pid, int sig)
{
    if (sig < 0 || sig >= NSIG) return -EINVAL;
    if (pid > 0) {
        proc_t *p = proc_find(pid);
        if (!p) return -ESRCH;
        if (!may_signal(p)) return -EPERM;
        if (sig) signal_proc(p, sig);
        return 0;
    }
    int grp = pid == 0 ? current->pgid : -pid;
    int found = 0, denied = 0;
    for (int i = 1; i < NPROC; i++) {
        if (procs[i].state != P_UNUSED && procs[i].pgid == grp) {
            found = 1;
            if (!may_signal(&procs[i])) { denied = 1; continue; }
            if (sig) signal_proc(&procs[i], sig);
        }
    }
    return !found ? -ESRCH : denied ? -EPERM : 0;
}

int sys_sbrk(int incr)
{
    uint32_t old = current->brk;
    if (incr == 0) return (int)old;
    uint32_t nb = old + incr;
    if (incr > 0) {
        if (nb < old || nb > USER_STACK_TOP - USER_STACK_MAX) return -ENOMEM;
        for (uint32_t va = (old + PAGE_SIZE - 1) & ~0xFFFu; va < nb; va += PAGE_SIZE)
            if (map_user_page(current->pd, va) < 0) return -ENOMEM;
    } else {
        if (nb < current->brk_base || nb > old) return -EINVAL;
    }
    current->brk = nb;
    return (int)old;
}

int sys_sleepms(uint32_t ms)
{
    uint32_t until = ticks + (ms + 1000 / HZ - 1) / (1000 / HZ);
    while ((int32_t)(until - ticks) > 0) {
        sleep_on((void *)&ticks);
        if (current->killed) return -EINTR;
    }
    return 0;
}

int sys_procinfo(int idx, struct kx_procinfo *pi)
{
    if (!user_ok(pi, sizeof *pi)) return -EFAULT;
    for (int i = idx; i < NPROC; i++) {
        proc_t *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_EMBRYO) continue;
        pi->pid = p->pid;
        pi->ppid = p->ppid;
        pi->pgid = p->pgid;
        pi->state = p->state == P_ZOMBIE ? 'Z' : p->state == P_SLEEPING ? 'S' : 'R';
        pi->mem_kb = p->pid ? pd_user_pages(p->pd) * 4 + KSTACK_SIZE / 1024 : 0;
        pi->ticks = p->cpu_ticks;
        pi->uid = p->uid;
        strlcpy(pi->name, p->name, sizeof pi->name);
        return i + 1;    /* next index */
    }
    return 0;
}
