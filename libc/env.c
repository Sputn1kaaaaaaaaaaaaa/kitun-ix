/* Environment variables: environ, getenv, setenv, unsetenv. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>

static char *empty[] = { NULL };
char **environ = empty;
static int owned;           /* environ was allocated by us */

void __libc_init_env(char **envp) { if (envp) environ = envp; }

static int find(const char *name, size_t nl)
{
    for (int i = 0; environ[i]; i++)
        if (!strncmp(environ[i], name, nl) && environ[i][nl] == '=') return i;
    return -1;
}

char *getenv(const char *name)
{
    int i = find(name, strlen(name));
    if (i >= 0) return environ[i] + strlen(name) + 1;
    /* sensible values for programs started without an environment */
    if (!strcmp(name, "PATH")) return "/bin:/sbin:/usr/bin";
    if (!strcmp(name, "HOME") || !strcmp(name, "USER")) {
        static char home[128], user[32];
        struct passwd *pw = getpwuid(geteuid());
        if (!pw) return !strcmp(name, "HOME") ? "/" : NULL;
        strncpy(home, pw->pw_dir, sizeof home - 1);
        strncpy(user, pw->pw_name, sizeof user - 1);
        return !strcmp(name, "HOME") ? home : user;
    }
    return NULL;
}

static int count(void) { int n = 0; while (environ[n]) n++; return n; }

static int own(int extra)
{
    int n = count();
    char **e = malloc(sizeof(char *) * (n + extra + 1));
    if (!e) return -1;
    for (int i = 0; i < n; i++) e[i] = environ[i];
    e[n] = NULL;
    if (owned) free(environ);
    environ = e;
    owned = 1;
    return 0;
}

int setenv(const char *name, const char *value, int overwrite)
{
    size_t nl = strlen(name);
    if (!nl || strchr(name, '=')) return -1;
    int i = find(name, nl);
    if (i >= 0 && !overwrite) return 0;
    char *kv = malloc(nl + strlen(value) + 2);
    if (!kv) return -1;
    strcpy(kv, name);
    kv[nl] = '=';
    strcpy(kv + nl + 1, value);
    if (i >= 0) { environ[i] = kv; return 0; }   /* old string may be on the stack: leak it */
    if (own(1) < 0) { free(kv); return -1; }
    int n = count();
    environ[n] = kv;
    environ[n + 1] = NULL;
    return 0;
}

int unsetenv(const char *name)
{
    int i = find(name, strlen(name));
    if (i < 0) return 0;
    for (; environ[i]; i++) environ[i] = environ[i + 1];
    return 0;
}

int clearenv(void)
{
    if (owned) free(environ);
    environ = empty;
    owned = 0;
    return 0;
}
