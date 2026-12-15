/* The console TTY: canonical line editing, ^C/^D/^U, raw mode, fg pgrp. */
#include "kernel.h"

#define TTY_BUF 2048

static char line[512];
static uint32_t line_len;
static char ring[TTY_BUF];
static uint32_t r_head, r_tail, r_count;
static int eof_pending;
static uint32_t intr_gen;
int tty_fg_pgrp;
int tty_mode = TTY_COOKED;

static void echo(const char *s, uint32_t n) { if (tty_mode != TTY_NOECHO) console_write(s, n); }

static void ring_put(char c)
{
    if (r_count == TTY_BUF) return;
    ring[r_head] = c;
    r_head = (r_head + 1) % TTY_BUF;
    r_count++;
}

void tty_input(char c)
{
    if (tty_mode == TTY_RAW) {
        ring_put(c);
        wakeup(&ring);
        return;
    }
    switch (c) {
    case 3:   /* ^C */
        console_write("^C\n", 3);
        line_len = 0;
        intr_gen++;
        if (tty_fg_pgrp > 0) kill_internal(-tty_fg_pgrp, SIGINT);
        wakeup(&ring);
        return;
    case 4:   /* ^D */
        if (line_len == 0) eof_pending++;
        for (uint32_t i = 0; i < line_len; i++) ring_put(line[i]);
        line_len = 0;
        wakeup(&ring);
        return;
    case 21:  /* ^U: kill line */
        while (line_len) { line_len--; echo("\b \b", 3); }
        return;
    case '\b':
        if (line_len) { line_len--; echo("\b \b", 3); }
        return;
    case '\n':
        echo("\n", 1);
        for (uint32_t i = 0; i < line_len; i++) ring_put(line[i]);
        ring_put('\n');
        line_len = 0;
        wakeup(&ring);
        return;
    case 27:  /* drop escape sequences in cooked mode */
        return;
    }
    if ((uint8_t)c < 32 && c != '\t') return;
    if (line_len < sizeof line - 1) {
        line[line_len++] = c;
        echo(&c, 1);
    }
}

void tty_input_str(const char *s)
{
    if (tty_mode == TTY_RAW) {
        while (*s) ring_put(*s++);
        wakeup(&ring);
    }
    /* cooked mode ignores cursor keys */
}

int tty_read(char *buf, uint32_t n)
{
    uint32_t gen = intr_gen;
    while (r_count == 0) {
        if (eof_pending && tty_mode != TTY_RAW) { eof_pending--; return 0; }
        sleep_on(&ring);
        if (current->killed) return -EINTR;
        if (gen != intr_gen) return -EINTR;
    }
    uint32_t i = 0;
    while (i < n && r_count) {
        char c = ring[r_tail];
        r_tail = (r_tail + 1) % TTY_BUF;
        r_count--;
        buf[i++] = c;
        if (c == '\n' && tty_mode != TTY_RAW) break;
    }
    return (int)i;
}

int tty_write(const char *buf, uint32_t n)
{
    console_write(buf, n);
    return (int)n;
}
