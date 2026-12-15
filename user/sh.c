/* ksh - the Kitun-ix shell.
 * Pipelines (|), redirection (< > >>), background jobs (&), lists (; && ||),
 * quoting ('..' ".." \x), $? and $$, comments, scripts (sh FILE), builtins.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <kitunix.h>
#include <pwd.h>

#define MAXTOK  256
#define MAXARGS 64
#define MAXCMDS 16

enum { T_WORD, T_PIPE, T_LT, T_GT, T_GTGT, T_AMP, T_SEMI, T_AND, T_OR, T_END };

typedef struct { int type; char *s; } tok_t;

typedef struct {
    char *argv[MAXARGS];
    int argc;
    char *in, *out;
    int append;
} cmd_t;

static int last_status;
static int interactive;
static pid_t shell_pgid;
static char hostname[32] = "kitunix";
static char username[32] = "?";

/* ---------------- tokenizer ---------------- */

static tok_t toks[MAXTOK];
static int ntoks;
static char strbuf[8192];
static int strpos;

static char *emit_start(void) { return &strbuf[strpos]; }
static void emit(char c) { if (strpos < (int)sizeof strbuf - 1) strbuf[strpos++] = c; }
static void emit_str(const char *s) { while (*s) emit(*s++); }

static int tokenize(const char *p)
{
    ntoks = 0;
    strpos = 0;
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\n') { p++; continue; }
        if (*p == '#') break;
        if (ntoks >= MAXTOK - 1) { fprintf(stderr, "sh: line too long\n"); return -1; }
        tok_t *t = &toks[ntoks++];
        t->s = NULL;
        if (*p == '|') { if (p[1] == '|') { t->type = T_OR; p += 2; } else { t->type = T_PIPE; p++; } continue; }
        if (*p == '&') { if (p[1] == '&') { t->type = T_AND; p += 2; } else { t->type = T_AMP; p++; } continue; }
        if (*p == ';') { t->type = T_SEMI; p++; continue; }
        if (*p == '<') { t->type = T_LT; p++; continue; }
        if (*p == '>') { if (p[1] == '>') { t->type = T_GTGT; p += 2; } else { t->type = T_GT; p++; } continue; }
        t->type = T_WORD;
        t->s = emit_start();
        while (*p && !strchr(" \t\n|&;<>", *p)) {
            if (*p == '\'') {
                p++;
                while (*p && *p != '\'') emit(*p++);
                if (*p != '\'') { fprintf(stderr, "sh: unterminated quote\n"); return -1; }
                p++;
            } else if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && (p[1] == '"' || p[1] == '\\' || p[1] == '$')) { emit(p[1]); p += 2; }
                    else if (*p == '$' && p[1] == '?') { emit('\x01'); p += 2; }
                    else if (*p == '$' && p[1] == '$') { char b[12]; snprintf(b, sizeof b, "%d", getpid()); emit_str(b); p += 2; }
                    else emit(*p++);
                }
                if (*p != '"') { fprintf(stderr, "sh: unterminated quote\n"); return -1; }
                p++;
            } else if (*p == '\\' && p[1]) {
                emit(p[1]); p += 2;
            } else if (*p == '$' && p[1] == '?') {
                emit('\x01'); p += 2;
            } else if (*p == '$' && p[1] == '$') {
                char b[12]; snprintf(b, sizeof b, "%d", getpid()); emit_str(b); p += 2;
            } else if (*p == '~' && t->s == emit_start() && (p[1] == '/' || p[1] == 0 || p[1] == ' ')) {
                emit_str(getenv("HOME")); p++;
            } else {
                emit(*p++);
            }
        }
        emit(0);
    }
    toks[ntoks].type = T_END;
    return 0;
}

/* ---------------- builtins ---------------- */

static void reap_jobs(void)
{
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG)) > 0)
        if (interactive) printf("[%d] done%s\n", pid, WIFSIGNALED(st) ? " (killed)" : "");
}

static int builtin(cmd_t *c, int *handled)
{
    *handled = 1;
    const char *n = c->argv[0];
    if (!strcmp(n, "cd")) {
        const char *dir = c->argc > 1 ? c->argv[1] : getenv("HOME");
        if (chdir(dir) < 0) { fprintf(stderr, "cd: %s: %s\n", dir, strerror(errno)); return 1; }
        return 0;
    }
    if (!strcmp(n, "pwd")) {
        char buf[256];
        if (getcwd(buf, sizeof buf)) printf("%s\n", buf);
        return 0;
    }
    if (!strcmp(n, "exit") || !strcmp(n, "logout")) {
        fflush(stdout);
        exit(c->argc > 1 ? atoi(c->argv[1]) : last_status);
    }
    if (!strcmp(n, "help")) {
        printf("Kitun-ix shell builtins: cd pwd exit logout help jobs wait\n"
               "Operators: cmd | cmd, < file, > file, >> file, cmd &, a ; b, a && b, a || b\n"
               "Programs live in /bin - try 'ls /bin'.\n"
               "Users: useradd, userdel, passwd, su, login, id, whoami, chmod, chown.\n");
        return 0;
    }
    if (!strcmp(n, "wait")) {
        int st;
        while (wait(&st) > 0) ;
        return 0;
    }
    if (!strcmp(n, "jobs")) {
        struct kx_procinfo pi;
        int idx = 0;
        while ((idx = kx_procinfo(idx, &pi)) > 0)
            if (pi.ppid == getpid()) printf("[%d] %c %s\n", pi.pid, pi.state, pi.name);
        return 0;
    }
    *handled = 0;
    return 0;
}

/* ---------------- execution ---------------- */

static int redirect(cmd_t *c)
{
    if (c->in) {
        int fd = open(c->in, O_RDONLY);
        if (fd < 0) { fprintf(stderr, "sh: %s: %s\n", c->in, strerror(errno)); return -1; }
        dup2(fd, 0); close(fd);
    }
    if (c->out) {
        int fd = open(c->out, O_WRONLY | O_CREAT | (c->append ? O_APPEND : O_TRUNC));
        if (fd < 0) { fprintf(stderr, "sh: %s: %s\n", c->out, strerror(errno)); return -1; }
        dup2(fd, 1); close(fd);
    }
    return 0;
}

static int run_pipeline(cmd_t *cmds, int n, int bg)
{
    if (n == 1 && !bg && !cmds[0].in && !cmds[0].out) {
        int handled;
        int r = builtin(&cmds[0], &handled);
        if (handled) return r;
    }
    pid_t pids[MAXCMDS];
    pid_t pgid = 0;
    int prev_read = -1;
    fflush(stdout);
    for (int i = 0; i < n; i++) {
        int pfd[2] = { -1, -1 };
        if (i < n - 1 && pipe(pfd) < 0) { perror("sh: pipe"); return 1; }
        pid_t pid = fork();
        if (pid < 0) { perror("sh: fork"); return 1; }
        if (pid == 0) {
            setpgid(0, pgid);
            if (!bg && interactive) tcsetpgrp(0, getpgrp());
            signal(SIGINT, SIG_DFL);
            if (prev_read >= 0) { dup2(prev_read, 0); close(prev_read); }
            if (pfd[1] >= 0) { dup2(pfd[1], 1); close(pfd[1]); close(pfd[0]); }
            if (redirect(&cmds[i]) < 0) _exit(1);
            int handled;
            int r = builtin(&cmds[i], &handled);
            if (handled) { fflush(stdout); _exit(r); }
            execvp(cmds[i].argv[0], cmds[i].argv);
            if (errno == ENOENT) fprintf(stderr, "sh: %s: command not found\n", cmds[i].argv[0]);
            else fprintf(stderr, "sh: %s: %s\n", cmds[i].argv[0], strerror(errno));
            _exit(127);
        }
        if (!pgid) pgid = pid;
        setpgid(pid, pgid);
        pids[i] = pid;
        if (prev_read >= 0) close(prev_read);
        if (pfd[1] >= 0) close(pfd[1]);
        prev_read = pfd[0];
    }
    if (bg) {
        printf("[%d]\n", pgid);
        return 0;
    }
    if (interactive) tcsetpgrp(0, pgid);
    int status = 0;
    for (int i = 0; i < n; i++) {
        int st = 0;
        while (waitpid(pids[i], &st, 0) < 0 && errno == EINTR) ;
        if (i == n - 1) status = st;
    }
    if (interactive) tcsetpgrp(0, shell_pgid);
    if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        if (sig == SIGTERM || sig == SIGKILL) printf("Terminated\n");
        return 128 + sig;
    }
    return WEXITSTATUS(status);
}

/* Parse tokens [*pos, ...) into a pipeline; stops at ; && || & or end. */
static int parse_pipeline(int *pos, cmd_t *cmds, int *ncmds, int *bg)
{
    int n = 0;
    *bg = 0;
    memset(&cmds[0], 0, sizeof cmds[0]);
    for (;;) {
        tok_t *t = &toks[*pos];
        if (t->type == T_WORD) {
            if (cmds[n].argc >= MAXARGS - 1) { fprintf(stderr, "sh: too many args\n"); return -1; }
            cmds[n].argv[cmds[n].argc++] = t->s;
            (*pos)++;
        } else if (t->type == T_LT || t->type == T_GT || t->type == T_GTGT) {
            tok_t *f = &toks[*pos + 1];
            if (f->type != T_WORD) { fprintf(stderr, "sh: syntax error: missing file name\n"); return -1; }
            if (t->type == T_LT) cmds[n].in = f->s;
            else { cmds[n].out = f->s; cmds[n].append = t->type == T_GTGT; }
            *pos += 2;
        } else if (t->type == T_PIPE) {
            if (!cmds[n].argc) { fprintf(stderr, "sh: syntax error near '|'\n"); return -1; }
            if (++n >= MAXCMDS) { fprintf(stderr, "sh: pipeline too long\n"); return -1; }
            memset(&cmds[n], 0, sizeof cmds[n]);
            (*pos)++;
        } else {
            if (t->type == T_AMP) { *bg = 1; (*pos)++; }
            break;
        }
    }
    if (!cmds[n].argc) {
        if (n == 0 && !*bg) { *ncmds = 0; return 0; }
        fprintf(stderr, "sh: syntax error\n");
        return -1;
    }
    cmds[n].argv[cmds[n].argc] = NULL;
    *ncmds = n + 1;
    return 0;
}

/* Expand the deferred $? markers now that earlier commands have run. */
static char xbuf[8192];
static int xpos;
static char *expand_word(char *w)
{
    if (!strchr(w, '\x01')) return w;
    char *start = &xbuf[xpos];
    for (; *w; w++) {
        if (*w == '\x01') {
            char b[12];
            snprintf(b, sizeof b, "%d", last_status);
            for (char *q = b; *q && xpos < (int)sizeof xbuf - 1; q++) xbuf[xpos++] = *q;
        } else if (xpos < (int)sizeof xbuf - 1) xbuf[xpos++] = *w;
    }
    xbuf[xpos++] = 0;
    return start;
}

static void run_line(const char *line)
{
    if (tokenize(line) < 0) { last_status = 2; return; }
    int pos = 0;
    int skip = 0;   /* set when && / || short-circuits */
    cmd_t cmds[MAXCMDS];
    while (toks[pos].type != T_END) {
        int n, bg;
        if (parse_pipeline(&pos, cmds, &n, &bg) < 0) { last_status = 2; return; }
        xpos = 0;
        for (int i = 0; i < n; i++) {
            for (int j = 0; j < cmds[i].argc; j++) cmds[i].argv[j] = expand_word(cmds[i].argv[j]);
            if (cmds[i].in) cmds[i].in = expand_word(cmds[i].in);
            if (cmds[i].out) cmds[i].out = expand_word(cmds[i].out);
            cmds[i].argv[cmds[i].argc] = NULL;
        }
        if (n > 0 && !skip) last_status = run_pipeline(cmds, n, bg);
        skip = 0;
        int sep = toks[pos].type;
        if (sep == T_AND) { skip = last_status != 0; pos++; }
        else if (sep == T_OR) { skip = last_status == 0; pos++; }
        else if (sep == T_SEMI) pos++;
        else if (sep != T_END && n == 0) { fprintf(stderr, "sh: syntax error\n"); last_status = 2; return; }
    }
}

static void prompt(void)
{
    char cwd[256];
    if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "?");
    /* show ~ for the home directory, like bash */
    const char *home = getenv("HOME");
    char shown[256];
    size_t hl = home ? strlen(home) : 0;
    if (hl > 1 && !strncmp(cwd, home, hl) && (cwd[hl] == 0 || cwd[hl] == '/'))
        snprintf(shown, sizeof shown, "~%s", cwd + hl);
    else
        snprintf(shown, sizeof shown, "%s", cwd);
    int root = geteuid() == 0;
    printf("\033[1;%dm%s@%s\033[0m:\033[1;34m%s\033[0m%c ", root ? 31 : 32, username, hostname, shown,
           root ? '#' : '$');
    fflush(stdout);
}

static void load_hostname(void)
{
    struct kx_utsname u;
    if (kx_uname(&u) == 0 && u.nodename[0]) strncpy(hostname, u.nodename, sizeof hostname - 1);
    struct passwd *pw = getpwuid(geteuid());
    if (pw) strncpy(username, pw->pw_name, sizeof username - 1);
    else snprintf(username, sizeof username, "%d", geteuid());
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "-c")) {
        run_line(argv[2]);
        return last_status;
    }
    if (argc > 1) {
        FILE *f = fopen(argv[1], "r");
        if (!f) { fprintf(stderr, "sh: %s: %s\n", argv[1], strerror(errno)); return 127; }
        char line[1024];
        while (fgets(line, sizeof line, f)) run_line(line);
        fclose(f);
        return last_status;
    }

    interactive = isatty(0);
    if (interactive) {
        signal(SIGINT, SIG_IGN);
        shell_pgid = getpid();
        setpgid(0, shell_pgid);
        tcsetpgrp(0, shell_pgid);
        load_hostname();
    }
    char line[1024];
    for (;;) {
        reap_jobs();
        if (interactive) { kx_ttymode(TTY_COOKED); prompt(); }
        int len = 0;
        for (;;) {
            int r = read(0, line + len, sizeof line - 1 - len);
            if (r < 0 && errno == EINTR) { len = -2; break; }
            if (r <= 0) { if (len == 0) len = -1; break; }
            len += r;
            if (line[len - 1] == '\n' || len >= (int)sizeof line - 1) break;
        }
        if (len == -2) continue;           /* ^C at the prompt */
        if (len == -1) {                   /* EOF */
            if (interactive) printf("exit\n");
            return last_status;
        }
        line[len] = 0;
        run_line(line);
    }
}
