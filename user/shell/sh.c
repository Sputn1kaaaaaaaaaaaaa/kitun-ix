/* ksh - the Kitun-ix shell.
 *
 * Pipelines (|), redirection (< > >>), background jobs (&), lists (; && ||),
 * quoting ('..' ".." \x), variables ($NAME ${NAME} $? $$, NAME=value,
 * export, unset), aliases, comments, scripts (sh FILE), sourcing (. FILE).
 *
 * Interactively it has a line editor: cursor keys, Home/End, Delete,
 * ^A ^E ^B ^F ^K ^U ^W ^L, history (Up/Down, ^P/^N, !!, !n, !prefix,
 * kept in ~/.sh_history) and Tab completion of commands and file names.
 * Startup files: /etc/profile, then ~/.shrc.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <kitunix.h>
#include <pwd.h>

#define MAXTOK  256
#define MAXARGS 64
#define MAXCMDS 16
#define MAXASSIGN 8
#define LINEMAX 1024

enum { T_WORD, T_PIPE, T_LT, T_GT, T_GTGT, T_AMP, T_SEMI, T_AND, T_OR, T_END };

/* in-word markers for expansions done just before a command runs */
#define VAR_START '\x01'
#define VAR_END   '\x02'

typedef struct { int type; char *s; } tok_t;

typedef struct {
    char *argv[MAXARGS];
    int argc;
    char *assign[MAXASSIGN];
    int nassign;
    char *in, *out;
    int append;
} cmd_t;

static int last_status;
static int interactive;
static pid_t shell_pgid;
static char hostname[32] = "kitunix";
static char username[32] = "?";

static void run_line(const char *line);

/* ---------------- shell variables and aliases ---------------- */

typedef struct { char *name, *val; } pair_t;
static pair_t vars[64], aliases[64];
static int nvars, naliases;

static int valid_name(const char *s, size_t n)
{
    if (!n || !((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z') || s[0] == '_')) return 0;
    for (size_t i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
              (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return 0;
    return 1;
}

static pair_t *pair_find(pair_t *t, int n, const char *name)
{
    for (int i = 0; i < n; i++) if (!strcmp(t[i].name, name)) return &t[i];
    return NULL;
}

static void pair_set(pair_t *t, int *n, const char *name, const char *val)
{
    pair_t *p = pair_find(t, *n, name);
    if (p) { free(p->val); p->val = strdup(val); return; }
    if (*n >= 64) { fprintf(stderr, "sh: too many variables\n"); return; }
    t[*n].name = strdup(name);
    t[*n].val = strdup(val);
    (*n)++;
}

static void pair_del(pair_t *t, int *n, const char *name)
{
    pair_t *p = pair_find(t, *n, name);
    if (!p) return;
    free(p->name); free(p->val);
    *p = t[--*n];
}

static int in_environ(const char *name)
{
    size_t l = strlen(name);
    for (char **e = environ; *e; e++) if (!strncmp(*e, name, l) && (*e)[l] == '=') return 1;
    return 0;
}

static const char *var_get(const char *name)
{
    pair_t *p = pair_find(vars, nvars, name);
    if (p) return p->val;
    return getenv(name);
}

static void var_set(const char *name, const char *val)
{
    if (in_environ(name)) setenv(name, val, 1);
    else pair_set(vars, &nvars, name, val);
}

/* "NAME=value" -> sets the variable; returns 0 if not an assignment */
static int assignment(const char *w, int export)
{
    const char *eq = strchr(w, '=');
    if (!eq || !valid_name(w, eq - w)) return 0;
    char name[64];
    size_t n = eq - w < 63 ? (size_t)(eq - w) : 63;
    memcpy(name, w, n); name[n] = 0;
    if (export) { pair_del(vars, &nvars, name); setenv(name, eq + 1, 1); }
    else var_set(name, eq + 1);
    return 1;
}

static int is_assignment(const char *w)
{
    const char *eq = strchr(w, '=');
    return eq && valid_name(w, eq - w);
}

/* ---------------- tokenizer ---------------- */

static tok_t toks[MAXTOK];
static int ntoks;
static char strbuf[8192];
static int strpos;

static char *emit_start(void) { return &strbuf[strpos]; }
static void emit(char c) { if (strpos < (int)sizeof strbuf - 1) strbuf[strpos++] = c; }
static void emit_str(const char *s) { while (*s) emit(*s++); }

/* $NAME ${NAME} $? $$ -> VAR_START name VAR_END (expanded later) */
static const char *scan_var(const char *p)
{
    p++;  /* '$' */
    if (*p == '?' || *p == '$') { emit(VAR_START); emit(*p); emit(VAR_END); return p + 1; }
    if (*p == '{') {
        const char *e = strchr(p, '}');
        if (!e) { emit('$'); return p; }
        emit(VAR_START);
        for (const char *q = p + 1; q < e; q++) emit(*q);
        emit(VAR_END);
        return e + 1;
    }
    const char *s = p;
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_') p++;
    if (p == s) { emit('$'); return p; }
    emit(VAR_START);
    while (s < p) emit(*s++);
    emit(VAR_END);
    return p;
}

static int tokenize(const char *p)
{
    ntoks = 0;
    strpos = 0;
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') { p++; continue; }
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
        while (*p && !strchr(" \t\r\n|&;<>", *p)) {
            if (*p == '\'') {
                p++;
                while (*p && *p != '\'') emit(*p++);
                if (*p != '\'') { fprintf(stderr, "sh: unterminated quote\n"); return -1; }
                p++;
            } else if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && (p[1] == '"' || p[1] == '\\' || p[1] == '$')) { emit(p[1]); p += 2; }
                    else if (*p == '$') p = scan_var(p);
                    else emit(*p++);
                }
                if (*p != '"') { fprintf(stderr, "sh: unterminated quote\n"); return -1; }
                p++;
            } else if (*p == '\\' && p[1]) {
                emit(p[1]); p += 2;
            } else if (*p == '$') {
                p = scan_var(p);
            } else if (*p == '~' && t->s == emit_start() && (!p[1] || strchr("/ \t\r\n|&;<>", p[1]))) {
                emit(VAR_START); emit_str("HOME"); emit(VAR_END); p++;
            } else {
                emit(*p++);
            }
        }
        emit(0);
    }
    toks[ntoks].type = T_END;
    return 0;
}

/* Expand the deferred variable markers now that earlier commands have run. */
static char xbuf[8192];
static int xpos;
static char *expand_word(char *w)
{
    if (!strchr(w, VAR_START)) return w;
    char *start = &xbuf[xpos];
    while (*w) {
        if (*w == VAR_START) {
            char name[64], b[12];
            int n = 0;
            for (w++; *w && *w != VAR_END; w++) if (n < 63) name[n++] = *w;
            if (*w) w++;
            name[n] = 0;
            const char *v;
            if (!strcmp(name, "?")) { snprintf(b, sizeof b, "%d", last_status); v = b; }
            else if (!strcmp(name, "$")) { snprintf(b, sizeof b, "%d", getpid()); v = b; }
            else v = var_get(name);
            if (!strcmp(name, "HOME") && !v) v = "/";
            for (; v && *v && xpos < (int)sizeof xbuf - 1; v++) xbuf[xpos++] = *v;
        } else {
            if (xpos < (int)sizeof xbuf - 1) xbuf[xpos++] = *w;
            w++;
        }
    }
    xbuf[xpos++] = 0;
    return start;
}

/* ---------------- history ---------------- */

#define HMAX 500
static char *hist[HMAX];
static int nhist;
static int hist_base = 1;           /* number of hist[0] */
static char hist_path[256];

static void hist_add_mem(const char *l)
{
    if (nhist == HMAX) { free(hist[0]); memmove(hist, hist + 1, sizeof(char *) * (HMAX - 1)); nhist--; hist_base++; }
    hist[nhist++] = strdup(l);
}

static void hist_load(void)
{
    const char *home = var_get("HOME");
    if (!home) return;
    snprintf(hist_path, sizeof hist_path, "%s/.sh_history", strcmp(home, "/") ? home : "");
    FILE *f = fopen(hist_path, "r");
    if (!f) return;
    char line[LINEMAX];
    int total = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (line[0]) { hist_add_mem(line); total++; }
    }
    fclose(f);
    if (total > 2 * HMAX) {        /* keep the file from growing forever */
        int fd = open(hist_path, O_WRONLY | O_CREAT | O_TRUNC);
        if (fd >= 0) {
            for (int i = 0; i < nhist; i++) { write(fd, hist[i], strlen(hist[i])); write(fd, "\n", 1); }
            close(fd);
        }
    }
}

static void hist_add(const char *l)
{
    if (!l[0] || l[0] == ' ') return;
    if (nhist && !strcmp(hist[nhist - 1], l)) return;
    hist_add_mem(l);
    if (!hist_path[0]) return;
    /* written immediately: VMs are often switched off without a shutdown */
    struct stat st;
    int fresh = stat(hist_path, &st) < 0;
    int fd = open(hist_path, O_WRONLY | O_CREAT | O_APPEND);
    if (fd < 0) return;
    if (fresh) chmod(hist_path, 0600);
    write(fd, l, strlen(l));
    write(fd, "\n", 1);
    close(fd);
}

/* !! !n !-n !prefix  ->  the matching history line. Returns -1 on error. */
static int hist_expand(const char *in, char *out, int max, int *changed)
{
    int o = 0, sq = 0;
    *changed = 0;
    for (const char *p = in; *p; ) {
        if (*p == '\'') sq = !sq;
        if (*p == '!' && !sq && p[1] && !strchr(" \t\n=(\"", p[1])) {
            const char *rep = NULL;
            const char *q = p + 1;
            if (*q == '!') { if (nhist) rep = hist[nhist - 1]; q++; }
            else if ((*q >= '0' && *q <= '9') || (*q == '-' && q[1] >= '0' && q[1] <= '9')) {
                int neg = *q == '-';
                if (neg) q++;
                int n = 0;
                while (*q >= '0' && *q <= '9') n = n * 10 + (*q++ - '0');
                int idx = neg ? nhist - n : n - hist_base;
                if (idx >= 0 && idx < nhist) rep = hist[idx];
            } else {
                const char *s = q;
                while (*q && !strchr(" \t\n;|&<>", *q)) q++;
                for (int i = nhist - 1; i >= 0; i--)
                    if (!strncmp(hist[i], s, q - s)) { rep = hist[i]; break; }
            }
            if (!rep) {
                fprintf(stderr, "sh: %.*s: event not found\n", (int)(q - p), p);
                return -1;
            }
            for (; *rep && o < max - 1; rep++) out[o++] = *rep;
            p = q;
            *changed = 1;
            continue;
        }
        if (o < max - 1) out[o++] = *p;
        p++;
    }
    out[o] = 0;
    return 0;
}

/* ---------------- aliases ---------------- */

/* Replace the first word of each simple command when it is an alias. */
static void alias_expand(const char *in, char *out, int max)
{
    int o = 0, cmdpos = 1, sq = 0, dq = 0;
    const char *p = in;
    while (*p && o < max - 1) {
        if (cmdpos && !sq && !dq && *p != ' ' && *p != '\t') {
            const char *e = p;
            while (*e && !strchr(" \t\n|&;<>'\"\\", *e)) e++;
            char w[64];
            size_t n = e - p;
            pair_t *a = NULL;
            if (n && n < sizeof w && (!*e || strchr(" \t\n|&;<>", *e))) {
                memcpy(w, p, n); w[n] = 0;
                a = pair_find(aliases, naliases, w);
            }
            cmdpos = 0;
            if (a) {
                for (const char *v = a->val; *v && o < max - 1; v++) out[o++] = *v;
                p = e;
                continue;
            }
        }
        char c = *p++;
        if (c == '\'' && !dq) sq = !sq;
        else if (c == '"' && !sq) dq = !dq;
        else if (!sq && !dq && strchr("|;&", c)) cmdpos = 1;
        out[o++] = c;
    }
    out[o] = 0;
}

/* ---------------- builtins ---------------- */

static void reap_jobs(void)
{
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG)) > 0)
        if (interactive) printf("[%d] done%s\n", pid, WIFSIGNALED(st) ? " (killed)" : "");
}

static int source_file(const char *path, int quiet)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        if (!quiet) fprintf(stderr, "sh: %s: %s\n", path, strerror(errno));
        return 1;
    }
    char line[LINEMAX];
    while (fgets(line, sizeof line, f)) run_line(line);
    fclose(f);
    return last_status;
}

static const char *builtin_names[] = {
    "cd", "pwd", "exit", "logout", "help", "wait", "jobs", "history", "export",
    "unset", "alias", "unalias", "source", "set", "type", NULL
};

static int is_builtin(const char *n)
{
    for (int i = 0; builtin_names[i]; i++) if (!strcmp(builtin_names[i], n)) return 1;
    return !strcmp(n, ".");
}

static int find_in_path(const char *name, char *out, size_t max)
{
    const char *path = var_get("PATH");
    if (!path) path = "/bin:/sbin";
    while (*path) {
        const char *e = strchr(path, ':');
        size_t dl = e ? (size_t)(e - path) : strlen(path);
        snprintf(out, max, "%.*s/%s", (int)dl, path, name);
        struct stat st;
        if (dl && stat(out, &st) == 0 && S_ISREG(st.st_type)) return 1;
        if (!e) break;
        path = e + 1;
    }
    return 0;
}

static void print_quoted(const char *s)
{
    putchar('\'');
    for (; *s; s++) { if (*s == '\'') fputs("'\\''", stdout); else putchar(*s); }
    putchar('\'');
}

static int builtin(cmd_t *c, int *handled)
{
    *handled = 1;
    const char *n = c->argv[0];
    if (!strcmp(n, "cd")) {
        const char *dir = c->argc > 1 ? c->argv[1] : var_get("HOME");
        char old[256];
        if (!getcwd(old, sizeof old)) old[0] = 0;
        if (dir && !strcmp(dir, "-")) {
            dir = var_get("OLDPWD");
            if (!dir) { fprintf(stderr, "cd: OLDPWD not set\n"); return 1; }
            printf("%s\n", dir);
        }
        if (!dir) dir = "/";
        if (chdir(dir) < 0) { fprintf(stderr, "cd: %s: %s\n", dir, strerror(errno)); return 1; }
        var_set("OLDPWD", old);
        return 0;
    }
    if (!strcmp(n, "pwd")) {
        char buf[256];
        if (getcwd(buf, sizeof buf)) printf("%s\n", buf);
        return 0;
    }
    if (!strcmp(n, "exit") || !strcmp(n, "logout")) {
        fflush(stdout);
        if (interactive) kx_ttymode(TTY_COOKED);
        exit(c->argc > 1 ? atoi(c->argv[1]) : last_status);
    }
    if (!strcmp(n, "help")) {
        printf("Kitun-ix shell builtins:\n"
               "  cd [DIR|-]  pwd  exit  logout  jobs  wait  history [-c]  help\n"
               "  export [NAME[=VALUE]]  unset NAME  set  alias [NAME=VALUE]  unalias NAME\n"
               "  . FILE (source)  type NAME\n"
               "Operators: cmd | cmd, < file, > file, >> file, cmd &, a ; b, a && b, a || b\n"
               "Variables: NAME=value, $NAME, ${NAME}, $? (last status), $$ (shell pid), ~\n"
               "Editing: arrows, Home/End, Del, Tab completion, ^A ^E ^K ^U ^W ^L,\n"
               "         Up/Down for history, !! (last command), !N, !prefix\n"
               "Startup files: /etc/profile, ~/.shrc.  History: ~/.sh_history\n"
               "Programs live in /bin - try 'ls /bin'.\n");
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
    if (!strcmp(n, "history")) {
        if (c->argc > 1 && !strcmp(c->argv[1], "-c")) {
            for (int i = 0; i < nhist; i++) free(hist[i]);
            nhist = 0;
            if (hist_path[0]) { int fd = open(hist_path, O_WRONLY | O_TRUNC); if (fd >= 0) close(fd); }
            return 0;
        }
        int from = 0;
        if (c->argc > 1) { from = nhist - atoi(c->argv[1]); if (from < 0) from = 0; }
        for (int i = from; i < nhist; i++) printf("%5d  %s\n", hist_base + i, hist[i]);
        return 0;
    }
    if (!strcmp(n, "export")) {
        if (c->argc == 1) {
            for (char **e = environ; *e; e++) printf("export %s\n", *e);
            return 0;
        }
        for (int i = 1; i < c->argc; i++) {
            if (assignment(c->argv[i], 1)) continue;
            if (!valid_name(c->argv[i], strlen(c->argv[i]))) { fprintf(stderr, "export: %s: bad name\n", c->argv[i]); return 1; }
            pair_t *p = pair_find(vars, nvars, c->argv[i]);
            if (p) { setenv(p->name, p->val, 1); pair_del(vars, &nvars, c->argv[i]); }
            else if (!in_environ(c->argv[i])) setenv(c->argv[i], "", 1);
        }
        return 0;
    }
    if (!strcmp(n, "unset")) {
        for (int i = 1; i < c->argc; i++) { pair_del(vars, &nvars, c->argv[i]); unsetenv(c->argv[i]); }
        return 0;
    }
    if (!strcmp(n, "set")) {
        for (char **e = environ; *e; e++) printf("%s\n", *e);
        for (int i = 0; i < nvars; i++) printf("%s=%s\n", vars[i].name, vars[i].val);
        return 0;
    }
    if (!strcmp(n, "alias")) {
        if (c->argc == 1)
            for (int i = 0; i < naliases; i++) { printf("alias %s=", aliases[i].name); print_quoted(aliases[i].val); putchar('\n'); }
        for (int i = 1; i < c->argc; i++) {
            char *eq = strchr(c->argv[i], '=');
            if (eq) { *eq = 0; pair_set(aliases, &naliases, c->argv[i], eq + 1); *eq = '='; continue; }
            pair_t *a = pair_find(aliases, naliases, c->argv[i]);
            if (!a) { fprintf(stderr, "alias: %s: not found\n", c->argv[i]); return 1; }
            printf("alias %s=", a->name); print_quoted(a->val); putchar('\n');
        }
        return 0;
    }
    if (!strcmp(n, "unalias")) {
        for (int i = 1; i < c->argc; i++) pair_del(aliases, &naliases, c->argv[i]);
        return 0;
    }
    if (!strcmp(n, "source") || !strcmp(n, ".")) {
        if (c->argc < 2) { fprintf(stderr, "%s: usage: %s FILE\n", n, n); return 2; }
        return source_file(c->argv[1], 0);
    }
    if (!strcmp(n, "type")) {
        int r = 0;
        for (int i = 1; i < c->argc; i++) {
            char path[256];
            pair_t *a = pair_find(aliases, naliases, c->argv[i]);
            if (a) printf("%s is aliased to '%s'\n", c->argv[i], a->val);
            else if (is_builtin(c->argv[i])) printf("%s is a shell builtin\n", c->argv[i]);
            else if (find_in_path(c->argv[i], path, sizeof path)) printf("%s is %s\n", c->argv[i], path);
            else { fprintf(stderr, "type: %s: not found\n", c->argv[i]); r = 1; }
        }
        return r;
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
    if (n == 1 && cmds[0].argc == 0) {          /* plain NAME=value */
        for (int i = 0; i < cmds[0].nassign; i++) assignment(cmds[0].assign[i], 0);
        return 0;
    }
    if (n == 1 && !bg && !cmds[0].in && !cmds[0].out && !cmds[0].nassign) {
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
            for (int k = 0; k < cmds[i].nassign; k++) assignment(cmds[i].assign[k], 1);
            if (cmds[i].argc == 0) _exit(0);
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
            if (cmds[n].argc == 0 && is_assignment(t->s) && cmds[n].nassign < MAXASSIGN) {
                cmds[n].assign[cmds[n].nassign++] = t->s;
            } else {
                if (cmds[n].argc >= MAXARGS - 1) { fprintf(stderr, "sh: too many args\n"); return -1; }
                cmds[n].argv[cmds[n].argc++] = t->s;
            }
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
    if (!cmds[n].argc && !cmds[n].nassign) {
        if (n == 0 && !*bg) { *ncmds = 0; return 0; }
        fprintf(stderr, "sh: syntax error\n");
        return -1;
    }
    cmds[n].argv[cmds[n].argc] = NULL;
    *ncmds = n + 1;
    return 0;
}

static void run_line(const char *line)
{
    static int depth;
    if (depth > 8) { fprintf(stderr, "sh: nesting too deep\n"); last_status = 2; return; }
    char *expanded = malloc(LINEMAX * 2);
    if (!expanded) return;
    alias_expand(line, expanded, LINEMAX * 2);
    depth++;
    /* tokens live in static buffers: keep a copy so nested (sourced) lines can reuse them */
    if (tokenize(expanded) < 0) { last_status = 2; goto out; }
    tok_t *mytoks = malloc(sizeof toks);
    char *mystr = malloc(sizeof strbuf);
    if (!mytoks || !mystr) { free(mytoks); free(mystr); goto out; }
    memcpy(mystr, strbuf, sizeof strbuf);
    for (int i = 0; i <= ntoks; i++) {
        mytoks[i] = toks[i];
        if (toks[i].s) mytoks[i].s = mystr + (toks[i].s - strbuf);
    }
    int pos = 0;
    int skip = 0;   /* set when && / || short-circuits */
    cmd_t cmds[MAXCMDS];
    while (mytoks[pos].type != T_END) {
        int n, bg;
        memcpy(toks, mytoks, sizeof toks);
        if (parse_pipeline(&pos, cmds, &n, &bg) < 0) { last_status = 2; break; }
        xpos = 0;
        for (int i = 0; i < n; i++) {
            for (int j = 0; j < cmds[i].argc; j++) cmds[i].argv[j] = expand_word(cmds[i].argv[j]);
            for (int j = 0; j < cmds[i].nassign; j++) cmds[i].assign[j] = expand_word(cmds[i].assign[j]);
            if (cmds[i].in) cmds[i].in = expand_word(cmds[i].in);
            if (cmds[i].out) cmds[i].out = expand_word(cmds[i].out);
            cmds[i].argv[cmds[i].argc] = NULL;
        }
        if (n > 0 && !skip) {
            /* xbuf may be reused by a sourced file: run from a private copy */
            char *saved = malloc(xpos + 1);
            if (saved && xpos) {
                memcpy(saved, xbuf, xpos);
                for (int i = 0; i < n; i++) {
                    for (int j = 0; j < cmds[i].argc; j++)
                        if (cmds[i].argv[j] >= xbuf && cmds[i].argv[j] < xbuf + sizeof xbuf) cmds[i].argv[j] = saved + (cmds[i].argv[j] - xbuf);
                    for (int j = 0; j < cmds[i].nassign; j++)
                        if (cmds[i].assign[j] >= xbuf && cmds[i].assign[j] < xbuf + sizeof xbuf) cmds[i].assign[j] = saved + (cmds[i].assign[j] - xbuf);
                    if (cmds[i].in >= xbuf && cmds[i].in < xbuf + sizeof xbuf) cmds[i].in = saved + (cmds[i].in - xbuf);
                    if (cmds[i].out >= xbuf && cmds[i].out < xbuf + sizeof xbuf) cmds[i].out = saved + (cmds[i].out - xbuf);
                }
            }
            last_status = run_pipeline(cmds, n, bg);
            free(saved);
        }
        skip = 0;
        int sep = mytoks[pos].type;
        if (sep == T_AND) { skip = last_status != 0; pos++; }
        else if (sep == T_OR) { skip = last_status == 0; pos++; }
        else if (sep == T_SEMI) pos++;
        else if (sep != T_END && n == 0) { fprintf(stderr, "sh: syntax error\n"); last_status = 2; break; }
    }
    free(mytoks);
    free(mystr);
out:
    depth--;
    free(expanded);
}

/* ---------------- line editor ---------------- */

static char prompt_str[384];
static int plen;                    /* visible width of the prompt */
static int width = 80;

static char ed[LINEMAX];
static int elen, ecur, tpos;        /* length, cursor, where the terminal cursor is */

static void out(const char *s, int n) { write(1, s, n); }
static void outs(const char *s) { out(s, strlen(s)); }

/* move the terminal cursor from index tpos to index to */
static void go(int to)
{
    int a = plen + tpos, b = plen + to;
    int dr = b / width - a / width, col = b % width;
    char seq[32];
    if (dr < 0) { snprintf(seq, sizeof seq, "\033[%dA", -dr); outs(seq); }
    if (dr > 0) { snprintf(seq, sizeof seq, "\033[%dB", dr); outs(seq); }
    if (dr || col != a % width) {
        outs("\r");
        if (col) { snprintf(seq, sizeof seq, "\033[%dC", col); outs(seq); }
    }
    tpos = to;
}

/* after printing up to the end, make a line that exactly filled the
 * screen width move the cursor to the next row, like the model assumes */
static void fix_wrap(void) { if (elen && (plen + elen) % width == 0) outs(" \r"); }

static void redraw_from(int from)
{
    go(from);
    out(ed + from, elen - from);
    tpos = elen;
    fix_wrap();
    outs("\033[J");
    go(ecur);
}

static void show_prompt(void) { outs(prompt_str); tpos = 0; }

static void full_redraw(void)
{
    show_prompt();
    ecur = ecur > elen ? elen : ecur;
    out(ed, elen);
    tpos = elen;
    fix_wrap();
    outs("\033[J");
    go(ecur);
}

static void insert(const char *s, int n)
{
    if (elen + n >= LINEMAX - 1) return;
    memmove(ed + ecur + n, ed + ecur, elen - ecur);
    memcpy(ed + ecur, s, n);
    elen += n;
    int from = ecur;
    ecur += n;
    if (ecur == elen && tpos == from) {      /* typing at the end: just echo */
        out(s, n);
        tpos = elen;
        fix_wrap();
    } else redraw_from(from);
}

static void delete_range(int a, int b)
{
    if (a >= b) return;
    memmove(ed + a, ed + b, elen - b);
    elen -= b - a;
    ecur = a;
    redraw_from(a);
}

static void set_line(const char *s)
{
    go(0);
    elen = strlen(s);
    if (elen > LINEMAX - 2) elen = LINEMAX - 2;
    memcpy(ed, s, elen);
    ecur = elen;
    redraw_from(0);
}

/* ---- tab completion ---- */

typedef struct { char name[64]; int dir; } cand_t;
static cand_t *cands;
static int ncand;

static void cand_add(const char *name, int dir)
{
    for (int i = 0; i < ncand; i++) if (!strcmp(cands[i].name, name)) return;
    if (ncand >= 512) return;
    strncpy(cands[ncand].name, name, 63);
    cands[ncand].name[63] = 0;
    cands[ncand].dir = dir;
    ncand++;
}

static int cand_cmp(const void *a, const void *b) { return strcmp(((cand_t *)a)->name, ((cand_t *)b)->name); }

static void scan_dir(const char *dir, const char *prefix, int only_exec)
{
    DIR *d = opendir(dir[0] ? dir : ".");
    if (!d) return;
    size_t pl = strlen(prefix);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (e->d_name[0] == '.' && prefix[0] != '.') continue;
        if (strncmp(e->d_name, prefix, pl)) continue;
        if (only_exec && e->d_type == DT_DIR) continue;
        cand_add(e->d_name, e->d_type == DT_DIR);
    }
    closedir(d);
}

static void complete(void)
{
    int ws = ecur;
    while (ws > 0 && !strchr(" \t|&;<>", ed[ws - 1])) ws--;
    char word[256];
    int wl = ecur - ws;
    if (wl >= (int)sizeof word) return;
    memcpy(word, ed + ws, wl);
    word[wl] = 0;
    int k = ws - 1;
    while (k >= 0 && (ed[k] == ' ' || ed[k] == '\t')) k--;
    int cmdpos = k < 0 || strchr("|&;", ed[k]);

    static cand_t store[512];
    cands = store;
    ncand = 0;
    const char *prefix;
    if (cmdpos && !strchr(word, '/')) {
        prefix = word;
        for (int i = 0; builtin_names[i]; i++)
            if (!strncmp(builtin_names[i], word, wl)) cand_add(builtin_names[i], 0);
        for (int i = 0; i < naliases; i++)
            if (!strncmp(aliases[i].name, word, wl)) cand_add(aliases[i].name, 0);
        const char *path = var_get("PATH");
        if (!path) path = "/bin:/sbin";
        char dir[128];
        while (*path) {
            const char *e = strchr(path, ':');
            size_t dl = e ? (size_t)(e - path) : strlen(path);
            if (dl && dl < sizeof dir) { memcpy(dir, path, dl); dir[dl] = 0; scan_dir(dir, word, 1); }
            if (!e) break;
            path = e + 1;
        }
    } else {
        char dir[256];
        char *slash = strrchr(word, '/');
        if (slash) {
            prefix = slash + 1;
            int dl = slash - word;
            if (word[0] == '~' && (dl == 1 || word[1] == '/')) {
                const char *home = var_get("HOME");
                snprintf(dir, sizeof dir, "%s%.*s", home ? home : "", dl - 1, word + 1);
            } else snprintf(dir, sizeof dir, "%.*s", dl ? dl : 1, dl ? word : "/");
        } else {
            prefix = word;
            dir[0] = 0;
        }
        scan_dir(dir, prefix, 0);
    }
    if (!ncand) return;
    size_t pl = strlen(prefix);
    if (ncand == 1) {
        const char *rest = cands[0].name + pl;
        insert(rest, strlen(rest));
        insert(cands[0].dir ? "/" : " ", 1);
        return;
    }
    /* longest common prefix */
    size_t common = strlen(cands[0].name);
    for (int i = 1; i < ncand; i++) {
        size_t j = 0;
        while (j < common && cands[i].name[j] == cands[0].name[j]) j++;
        common = j;
    }
    if (common > pl) { insert(cands[0].name + pl, common - pl); return; }
    /* ambiguous: list them */
    qsort(cands, ncand, sizeof *cands, cand_cmp);
    go(elen);
    outs("\n");
    size_t maxw = 0;
    for (int i = 0; i < ncand; i++) {
        size_t l = strlen(cands[i].name) + cands[i].dir;
        if (l > maxw) maxw = l;
    }
    int colw = maxw + 2, cols = width / colw;
    if (cols < 1) cols = 1;
    int rows = (ncand + cols - 1) / cols;
    char line[256];
    for (int r = 0; r < rows; r++) {
        int o = 0;
        for (int c = 0; c < cols; c++) {
            int i = c * rows + r;
            if (i >= ncand) break;
            o += snprintf(line + o, sizeof line - o, "%s%s", cands[i].name, cands[i].dir ? "/" : "");
            if (c < cols - 1 && (c + 1) * rows + r < ncand)
                while (o < (c + 1) * colw && o < (int)sizeof line - 1) line[o++] = ' ';
        }
        line[o++] = '\n';
        out(line, o);
    }
    full_redraw();
}

/* Read one line with editing. Returns length, -1 on EOF, -2 when cancelled. */
static int read_line(char *buf, int max)
{
    struct kx_winsize ws;
    if (kx_ttysize(&ws) == 0 && ws.cols > 10) width = ws.cols;
    kx_ttymode(TTY_RAW);
    elen = ecur = 0;
    show_prompt();
    int hidx = nhist;
    char saved[LINEMAX] = "";
    int result;
    for (;;) {
        char c;
        int r = read(0, &c, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { result = elen ? elen : -1; break; }
        if (c == '\n' || c == '\r') { go(elen); outs("\n"); result = elen; break; }
        if (c == 3) { go(elen); outs("^C\n"); result = -2; break; }
        if (c == 4) {
            if (!elen) { outs("\n"); result = -1; break; }
            if (ecur < elen) delete_range(ecur, ecur + 1);
            continue;
        }
        int key = c;
        if (c == 27) {
            char s[8];
            int n = 0;
            if (read(0, &s[0], 1) != 1) continue;
            if (s[0] != '[' && s[0] != 'O') continue;
            while (n < 6 && read(0, &s[n], 1) == 1) {
                if ((s[n] >= 'A' && s[n] <= 'Z') || s[n] == '~') { n++; break; }
                n++;
            }
            s[n] = 0;
            if (!strcmp(s, "A")) key = 16;          /* up    -> ^P */
            else if (!strcmp(s, "B")) key = 14;     /* down  -> ^N */
            else if (!strcmp(s, "C")) key = 6;      /* right -> ^F */
            else if (!strcmp(s, "D")) key = 2;      /* left  -> ^B */
            else if (!strcmp(s, "H") || !strcmp(s, "1~") || !strcmp(s, "7~")) key = 1;
            else if (!strcmp(s, "F") || !strcmp(s, "4~") || !strcmp(s, "8~")) key = 5;
            else if (!strcmp(s, "3~")) key = 0x7f;  /* Delete */
            else continue;
        }
        switch (key) {
        case 1: go(0); ecur = 0; break;
        case 5: go(elen); ecur = elen; break;
        case 2: if (ecur > 0) { ecur--; go(ecur); } break;
        case 6: if (ecur < elen) { ecur++; go(ecur); } break;
        case '\b': if (ecur > 0) delete_range(ecur - 1, ecur); break;
        case 0x7f: if (ecur < elen) delete_range(ecur, ecur + 1); break;
        case 11: elen = ecur; redraw_from(ecur); break;
        case 21: delete_range(0, ecur); break;
        case 23: {
            int a = ecur;
            while (a > 0 && ed[a - 1] == ' ') a--;
            while (a > 0 && ed[a - 1] != ' ') a--;
            delete_range(a, ecur);
            break;
        }
        case 12: outs("\033[2J\033[H"); full_redraw(); break;
        case '\t': complete(); break;
        case 16:
        case 14:
            if (key == 16 && hidx > 0) {
                if (hidx == nhist) { ed[elen] = 0; strcpy(saved, ed); }
                set_line(hist[--hidx]);
            } else if (key == 14 && hidx < nhist) {
                hidx++;
                set_line(hidx == nhist ? saved : hist[hidx]);
            }
            break;
        default:
            if ((unsigned char)c >= 32) insert(&c, 1);
        }
    }
    kx_ttymode(TTY_COOKED);
    if (result >= 0) {
        int n = elen < max - 1 ? elen : max - 1;
        memcpy(buf, ed, n);
        buf[n] = 0;
        result = n;
    }
    return result;
}

static void make_prompt(void)
{
    char cwd[256];
    if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "?");
    /* show ~ for the home directory, like bash */
    const char *home = var_get("HOME");
    char shown[256];
    size_t hl = home ? strlen(home) : 0;
    if (hl > 1 && !strncmp(cwd, home, hl) && (cwd[hl] == 0 || cwd[hl] == '/'))
        snprintf(shown, sizeof shown, "~%s", cwd + hl);
    else
        snprintf(shown, sizeof shown, "%s", cwd);
    int root = geteuid() == 0;
    snprintf(prompt_str, sizeof prompt_str, "\033[1;%dm%s@%s\033[0m:\033[1;34m%s\033[0m%c ",
             root ? 31 : 32, username, hostname, shown, root ? '#' : '$');
    plen = strlen(username) + 1 + strlen(hostname) + 1 + strlen(shown) + 2;
}

static void load_identity(void)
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
        char line[LINEMAX];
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
        load_identity();
        source_file("/etc/profile", 1);
        const char *home = var_get("HOME");
        if (home) {
            char rc[256];
            snprintf(rc, sizeof rc, "%s/.shrc", strcmp(home, "/") ? home : "");
            source_file(rc, 1);
        }
        hist_load();
    }
    char line[LINEMAX], exp[LINEMAX];
    for (;;) {
        reap_jobs();
        int len;
        if (interactive) {
            fflush(stdout);
            make_prompt();
            len = read_line(line, sizeof line);
            if (len == -2) { last_status = 130; continue; }
        } else {
            len = 0;
            for (;;) {
                int r = read(0, line + len, sizeof line - 1 - len);
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) { if (len == 0) len = -1; break; }
                len += r;
                if (line[len - 1] == '\n' || len >= (int)sizeof line - 1) break;
            }
            if (len >= 0) line[len] = 0;
        }
        if (len == -1) {                   /* EOF */
            if (interactive) printf("exit\n");
            return last_status;
        }
        if (interactive) {
            int changed;
            if (hist_expand(line, exp, sizeof exp, &changed) < 0) { last_status = 1; continue; }
            if (changed) printf("%s\n", exp);
            hist_add(exp);
            run_line(exp);
        } else run_line(line);
    }
}
