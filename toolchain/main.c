/* Multi-call entry point and the `cc` driver. */
#include "cc.h"

#ifndef KCC_PREFIX
#define KCC_PREFIX "/usr"
#endif

static StrList inputs;
static StrList lib_dirs;
static StrList libs_and_objs;     /* in command-line order: "-lname" or a path */
static StrList defines;           /* "-Dx=y" / "-Ux" in order */
static char *opt_o;
static int opt_c, opt_S, opt_E, opt_v;
static int opt_nostdinc, opt_nostdlib, opt_nostartfiles;

static void usage(void)
{
    fprintf(stderr,
        "usage: cc [options] file...\n"
        "  -c            compile/assemble only, write .o files\n"
        "  -S            compile only, write .s files\n"
        "  -E            preprocess only, write to stdout (or -o)\n"
        "  -o FILE       output file (default a.out)\n"
        "  -I DIR        add an include directory\n"
        "  -D NAME[=V]   define a macro    -U NAME   undefine a macro\n"
        "  -L DIR        add a library directory\n"
        "  -l NAME       link with libNAME.a\n"
        "  -nostdinc  -nostdlib  -nostartfiles  -v\n"
        "Inputs: .c (C), .S (preprocessed assembly), .s (assembly), .o, .a\n"
        "Other tools in this program: as, ld, ar (run as `cc --as ...` too)\n");
}

static char *take_arg(int argc, char **argv, int *i, const char *opt)
{
    int n = strlen(opt);
    if (argv[*i][n]) return argv[*i] + n;
    if (*i + 1 >= argc) fatal("missing argument to %s", opt);
    return argv[++*i];
}

static char *replace_ext(const char *path, const char *ext)
{
    char *base = path_base(path);
    char *dot = strrchr(base, '.');
    if (dot) *dot = 0;
    return format("%s%s", base, ext);
}

static void setup_preprocessor(void)
{
    cpp_init();
    for (int i = 0; i < defines.len; i++) {
        char *d = defines.items[i];
        if (d[1] == 'U') {
            cpp_undef(d + 2);
            continue;
        }
        char *name = xstrdup(d + 2);
        char *eq = strchr(name, '=');
        if (eq) {
            *eq = 0;
            cpp_define(name, eq + 1);
        } else {
            cpp_define(name, "1");
        }
    }
}

/* Preprocess (and for C, compile) a source file. Result: text in *out. */
static void run_frontend(const char *path, int is_c, Buf *out)
{
    cpp_asm_mode = !is_c;
    setup_preprocessor();
    Token *tok = tokenize_file(path);
    if (!tok) fatal("%s: cannot open file", path);
    tok = preprocess(tok);
    if (opt_E || !is_c) {
        print_tokens(out, tok);
        return;
    }
    convert_pp_tokens(tok);
    Obj *prog = parse(tok);
    codegen(prog, out, path);
}

static void write_out(const char *path, const char *data, int len)
{
    if (!path || !strcmp(path, "-")) {
        fwrite(data, 1, len, stdout);
        fflush(stdout);
        return;
    }
    if (write_file(path, data, len) < 0) fatal("%s: cannot write file", path);
}

int cc_main(int argc, char **argv)
{
    progname = "cc";
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(); return 0; }
        if (!strcmp(a, "-o")) { opt_o = take_arg(argc, argv, &i, "-o"); continue; }
        if (!strncmp(a, "-o", 2)) { opt_o = a + 2; continue; }
        if (!strcmp(a, "-c")) { opt_c = 1; continue; }
        if (!strcmp(a, "-S")) { opt_S = 1; continue; }
        if (!strcmp(a, "-E")) { opt_E = 1; continue; }
        if (!strcmp(a, "-v")) { opt_v = 1; continue; }
        if (!strncmp(a, "-I", 2)) { strlist_push(&include_paths, take_arg(argc, argv, &i, "-I")); continue; }
        if (!strncmp(a, "-D", 2)) { strlist_push(&defines, format("-D%s", take_arg(argc, argv, &i, "-D"))); continue; }
        if (!strncmp(a, "-U", 2)) { strlist_push(&defines, format("-U%s", take_arg(argc, argv, &i, "-U"))); continue; }
        if (!strncmp(a, "-L", 2)) { strlist_push(&lib_dirs, take_arg(argc, argv, &i, "-L")); continue; }
        if (!strncmp(a, "-l", 2)) { strlist_push(&libs_and_objs, format("-l%s", take_arg(argc, argv, &i, "-l"))); continue; }
        if (!strcmp(a, "-nostdinc")) { opt_nostdinc = 1; continue; }
        if (!strcmp(a, "-nostdlib")) { opt_nostdlib = 1; opt_nostartfiles = 1; continue; }
        if (!strcmp(a, "-nostartfiles")) { opt_nostartfiles = 1; continue; }
        if (!strcmp(a, "-nodefaultlibs")) { opt_nostdlib = 1; continue; }
        /* accepted for compatibility and ignored */
        if (!strncmp(a, "-O", 2) || !strncmp(a, "-W", 2) || !strncmp(a, "-g", 2) || !strncmp(a, "-f", 2) ||
            !strncmp(a, "-m", 2) || !strncmp(a, "-std=", 5) || !strcmp(a, "-static") || !strcmp(a, "-pipe") ||
            !strcmp(a, "-s") || !strcmp(a, "-w") || !strcmp(a, "-ansi") || !strcmp(a, "-pedantic"))
            continue;
        if (a[0] == '-' && a[1]) fatal("unknown option: %s", a);
        strlist_push(&inputs, a);
        strlist_push(&libs_and_objs, a);
    }
    if (!inputs.len) {
        usage();
        return 1;
    }
    if (opt_o && (opt_c || opt_S) && inputs.len > 1) fatal("cannot specify -o with -c or -S and multiple files");

    if (!opt_nostdinc) {
        strlist_push(&sys_include_paths, KCC_PREFIX "/lib/cc/include");
        strlist_push(&sys_include_paths, KCC_PREFIX "/include");
    }
    if (!opt_nostdlib) strlist_push(&lib_dirs, KCC_PREFIX "/lib");

    LinkJob job = {0};
    int link = !opt_c && !opt_S && !opt_E;
    if (link && !opt_nostartfiles) {
        char *crt0 = KCC_PREFIX "/lib/crt0.o";
        char *data;
        int len;
        if (read_file(crt0, &data, &len) < 0) fatal("%s: cannot open (use -nostartfiles?)", crt0);
        link_add(&job, crt0, data, len);
    }

    for (int i = 0; i < libs_and_objs.len; i++) {
        char *in = libs_and_objs.items[i];
        if (in[0] == '-' && in[1] == 'l') {
            if (!link) continue;
            char *path = find_library(&lib_dirs, in + 2);
            if (!path) fatal("cannot find library -l%s", in + 2);
            char *data;
            int len;
            if (read_file(path, &data, &len) < 0) fatal("%s: cannot open", path);
            link_add(&job, path, data, len);
            continue;
        }

        int is_c = ends_with(in, ".c");
        int is_S = ends_with(in, ".S");
        int is_s = ends_with(in, ".s");
        if (!is_c && !is_S && !is_s) {
            if (!link) continue;   /* objects/archives are only used when linking */
            char *data;
            int len;
            if (read_file(in, &data, &len) < 0) fatal("%s: cannot open", in);
            link_add(&job, in, data, len);
            continue;
        }

        Buf text = {0};
        if (is_s && !opt_E) {
            char *data;
            int len;
            if (read_file(in, &data, &len) < 0) fatal("%s: cannot open", in);
            buf_write(&text, data, len);
        } else {
            if (opt_v) fprintf(stderr, "cc: %s %s\n", is_c ? "compiling" : "preprocessing", in);
            run_frontend(in, is_c, &text);
        }
        if (opt_E) {
            write_out(opt_o, text.data, text.len);
            continue;
        }
        if (opt_S) {
            if (!is_c) continue;
            write_out(opt_o ? opt_o : replace_ext(in, ".s"), text.data, text.len);
            continue;
        }
        buf_putc(&text, 0);
        Buf obj = {0};
        if (opt_v) fprintf(stderr, "cc: assembling %s\n", in);
        if (assemble(in, text.data, &obj) != 0) return 1;
        free(text.data);
        if (opt_c) {
            write_out(opt_o ? opt_o : replace_ext(in, ".o"), obj.data, obj.len);
            continue;
        }
        link_add(&job, replace_ext(in, ".o"), obj.data, obj.len);
    }

    if (!link) return 0;

    if (!opt_nostdlib) {
        char *path = find_library(&lib_dirs, "c");
        if (!path) fatal("cannot find the C library (libc.a)");
        char *data;
        int len;
        if (read_file(path, &data, &len) < 0) fatal("%s: cannot open", path);
        link_add(&job, path, data, len);
    }
    job.output = opt_o ? opt_o : "a.out";
    if (opt_v) fprintf(stderr, "cc: linking %s\n", job.output);
    progname = "ld";
    return link_run(&job);
}

int main(int argc, char **argv)
{
    char *name = path_base(argv[0]);
    if (argc > 1 && !strcmp(argv[1], "--as")) return as_main(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "--ld")) return ld_main(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "--ar")) return ar_main(argc - 1, argv + 1);
    if (!strcmp(name, "as")) return as_main(argc, argv);
    if (!strcmp(name, "ld")) return ld_main(argc, argv);
    if (!strcmp(name, "ar")) return ar_main(argc, argv);
    return cc_main(argc, argv);
}
