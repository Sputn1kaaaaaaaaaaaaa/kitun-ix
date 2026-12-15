/* System call dispatch (int 0x80). */
#include "kernel.h"

static int sys_uname(struct kx_utsname *u)
{
    if (!user_ok(u, sizeof *u)) return -EFAULT;
    memset(u, 0, sizeof *u);
    strcpy(u->sysname, KX_SYSNAME);
    strcpy(u->release, KX_RELEASE);
    strcpy(u->machine, KX_MACHINE);
    strlcpy(u->version, "#1 " __DATE__ " " __TIME__, sizeof u->version);
    /* hostname comes from /etc/hostname when present */
    inode_t *h = vfs_lookup("/etc/hostname");
    int n;
    if (h && (n = vfs_read_inode(h, u->nodename, sizeof u->nodename - 1, 0)) > 0) {
        for (int i = 0; i < n; i++) if (u->nodename[i] == '\n') u->nodename[i] = 0;
    } else {
        strcpy(u->nodename, "kitunix");
    }
    return 0;
}

static int sys_meminfo(struct kx_meminfo *m)
{
    if (!user_ok(m, sizeof *m)) return -EFAULT;
    m->total_kb = pmm_total_kb();
    m->free_kb = pmm_free_kb();
    m->heap_total_kb = heap_total() / 1024;
    m->heap_used_kb = heap_used() / 1024;
    int n = 0;
    for (int i = 1; i < NPROC; i++) if (procs[i].state != P_UNUSED) n++;
    m->nprocs = n;
    return 0;
}

static int sys_setpgid(int pid, int pgid)
{
    proc_t *p = pid == 0 ? current : proc_find(pid);
    if (!p) return -ESRCH;
    if (p != current && p->ppid != current->pid) return -ESRCH;
    if (pgid < 0) return -EINVAL;
    p->pgid = pgid == 0 ? p->pid : pgid;
    return 0;
}

static int sys_getpgid(int pid)
{
    proc_t *p = pid == 0 ? current : proc_find(pid);
    return p ? p->pgid : -ESRCH;
}

static int sys_signal(int sig, int disp)
{
    if (sig <= 0 || sig >= NSIG || sig == SIGKILL) return -EINVAL;
    int old = (current->sig_ignore >> sig) & 1;
    if (disp == SIG_IGN_) current->sig_ignore |= 1u << sig;
    else current->sig_ignore &= ~(1u << sig);
    return old;
}

static int sys_setuid(int uid)
{
    if (uid < 0) return -EINVAL;
    if (current->euid == 0) { current->uid = current->euid = uid; return 0; }
    if (uid == current->uid) { current->euid = uid; return 0; }
    return -EPERM;
}

static int sys_setgid(int gid)
{
    if (gid < 0) return -EINVAL;
    if (current->euid == 0) { current->gid = current->egid = gid; return 0; }
    if (gid == current->gid) { current->egid = gid; return 0; }
    return -EPERM;
}

static int sys_ttysize(struct kx_winsize *w)
{
    if (!user_ok(w, sizeof *w)) return -EFAULT;
    w->rows = console_rows;
    w->cols = console_cols;
    return 0;
}

void syscall_dispatch(regs_t *r)
{
    uint32_t a = r->ebx, b = r->ecx, c = r->edx;
    int ret;
    switch (r->eax) {
    case SYS_EXIT:     do_exit((a & 0xff) << 8);
    case SYS_FORK:     ret = sys_fork(); break;
    case SYS_READ:     ret = sys_read(a, (char *)b, c); break;
    case SYS_WRITE:    ret = sys_write(a, (const char *)b, c); break;
    case SYS_OPEN:     ret = sys_open((const char *)a, b); break;
    case SYS_CLOSE:    ret = sys_close(a); break;
    case SYS_WAITPID:  ret = sys_waitpid(a, (int *)b, c); break;
    case SYS_EXECVE:   ret = sys_execve((const char *)a, (char *const *)b, (char *const *)c); break;
    case SYS_GETPID:   ret = current->pid; break;
    case SYS_SBRK:     ret = sys_sbrk((int)a); break;
    case SYS_READDIR:  ret = sys_readdir(a, (struct kx_dirent *)b); break;
    case SYS_CHDIR:    ret = sys_chdir((const char *)a); break;
    case SYS_GETCWD:   ret = sys_getcwd((char *)a, b); break;
    case SYS_STAT:     ret = sys_stat((const char *)a, (struct kx_stat *)b); break;
    case SYS_FSTAT:    ret = sys_fstat(a, (struct kx_stat *)b); break;
    case SYS_MKDIR:    ret = sys_mkdir((const char *)a); break;
    case SYS_UNLINK:   ret = sys_unlink((const char *)a); break;
    case SYS_RMDIR:    ret = sys_rmdir((const char *)a); break;
    case SYS_RENAME:   ret = sys_rename((const char *)a, (const char *)b); break;
    case SYS_PIPE:     ret = sys_pipe((int *)a); break;
    case SYS_DUP:      ret = sys_dup(a); break;
    case SYS_DUP2:     ret = sys_dup2(a, b); break;
    case SYS_KILL:     ret = sys_kill((int)a, (int)b); break;
    case SYS_SLEEPMS:  ret = sys_sleepms(a); break;
    case SYS_UPTIMEMS: ret = (int)(ticks * (1000 / HZ)); break;
    case SYS_GETPPID:  ret = current->ppid; break;
    case SYS_PROCINFO: ret = sys_procinfo((int)a, (struct kx_procinfo *)b); break;
    case SYS_LSEEK:    ret = sys_lseek(a, (int)b, c); break;
    case SYS_REBOOT:   if (current->euid != 0) { ret = -EPERM; break; }
                       sys_reboot(a); ret = -EIO; break;
    case SYS_UNAME:    ret = sys_uname((struct kx_utsname *)a); break;
    case SYS_MEMINFO:  ret = sys_meminfo((struct kx_meminfo *)a); break;
    case SYS_SETPGID:  ret = sys_setpgid((int)a, (int)b); break;
    case SYS_GETPGID:  ret = sys_getpgid((int)a); break;
    case SYS_TCSETPGRP: tty_fg_pgrp = (int)a; ret = 0; break;
    case SYS_TCGETPGRP: ret = tty_fg_pgrp; break;
    case SYS_TIME:     ret = (int)now_epoch(); break;
    case SYS_SIGNAL:   ret = sys_signal((int)a, (int)b); break;
    case SYS_TTYMODE:  ret = tty_mode; if (a <= TTY_NOECHO) tty_mode = a; break;
    case SYS_YIELD:    schedule(); ret = 0; break;
    case SYS_TTYSIZE:  ret = sys_ttysize((struct kx_winsize *)a); break;
    case SYS_GETUID:   ret = current->uid; break;
    case SYS_GETEUID:  ret = current->euid; break;
    case SYS_GETGID:   ret = current->gid; break;
    case SYS_GETEGID:  ret = current->egid; break;
    case SYS_SETUID:   ret = sys_setuid((int)a); break;
    case SYS_SETGID:   ret = sys_setgid((int)a); break;
    case SYS_CHMOD:    ret = sys_chmod((const char *)a, b); break;
    case SYS_CHOWN:    ret = sys_chown((const char *)a, (int)b, (int)c); break;
    case SYS_MOUNT:    ret = sys_mount((const char *)a, (const char *)b, (int)c); break;
    case SYS_UMOUNT:   ret = sys_umount((const char *)a); break;
    case SYS_SYNC:     ata_flush(); ret = 0; break;
    case SYS_STATFS:   ret = sys_statfs((const char *)a, (struct kx_statfs *)b); break;
    default:           ret = -ENOSYS; break;
    }
    r->eax = (uint32_t)ret;
}
