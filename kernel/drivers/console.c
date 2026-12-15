/* VGA text console with a small ANSI escape parser, mirrored to COM1. */
#include "kernel.h"

#define COM1 0x3F8
#define VGA_W 80
#define VGA_H 25

int console_rows = VGA_H, console_cols = VGA_W;

static volatile uint16_t *const vga = (uint16_t *)0xB8000;
static int cx, cy;
static uint8_t attr = 0x07;
static int serial_ok;
static int wrap_pending;       /* last column written; wrap on next printable */

/* escape state */
static int esc_state;          /* 0 normal, 1 got ESC, 2 CSI */
static int esc_args[8], esc_nargs, esc_priv;

static const uint8_t ansi_to_vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

static void hw_cursor(void)
{
    uint16_t pos = cy * VGA_W + cx;
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, pos >> 8);
}

static void clear_range(int from, int to)
{
    for (int i = from; i < to; i++) vga[i] = (uint16_t)attr << 8 | ' ';
}

static void scroll(void)
{
    for (int i = 0; i < (VGA_H - 1) * VGA_W; i++) vga[i] = vga[i + VGA_W];
    clear_range((VGA_H - 1) * VGA_W, VGA_H * VGA_W);
    cy = VGA_H - 1;
}

static void serial_putc(char c)
{
    if (!serial_ok) return;
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++) ;
    outb(COM1, (uint8_t)c);
}

static void csi_dispatch(char cmd)
{
    int a0 = esc_nargs > 0 ? esc_args[0] : 0;
    int a1 = esc_nargs > 1 ? esc_args[1] : 0;
    if (esc_priv) return;  /* e.g. ESC[?25l: ignore */
    if (cmd == 'K' && wrap_pending) return;   /* cursor is past the last column */
    if (cmd != 'm') wrap_pending = 0;
    switch (cmd) {
    case 'H': case 'f':
        cy = (a0 ? a0 : 1) - 1; cx = (a1 ? a1 : 1) - 1;
        if (cy >= VGA_H) cy = VGA_H - 1;
        if (cx >= VGA_W) cx = VGA_W - 1;
        break;
    case 'A': cy -= a0 ? a0 : 1; if (cy < 0) cy = 0; break;
    case 'B': cy += a0 ? a0 : 1; if (cy >= VGA_H) cy = VGA_H - 1; break;
    case 'C': cx += a0 ? a0 : 1; if (cx >= VGA_W) cx = VGA_W - 1; break;
    case 'D': cx -= a0 ? a0 : 1; if (cx < 0) cx = 0; break;
    case 'J':
        if (a0 == 2 || a0 == 3) { clear_range(0, VGA_W * VGA_H); cx = cy = 0; }
        else if (a0 == 0) clear_range(cy * VGA_W + cx, VGA_W * VGA_H);
        break;
    case 'K':
        if (a0 == 0) clear_range(cy * VGA_W + cx, (cy + 1) * VGA_W);
        else if (a0 == 2) clear_range(cy * VGA_W, (cy + 1) * VGA_W);
        break;
    case 'm':
        if (esc_nargs == 0) { attr = 0x07; break; }
        for (int i = 0; i < esc_nargs; i++) {
            int a = esc_args[i];
            if (a == 0) attr = 0x07;
            else if (a == 1) attr |= 0x08;
            else if (a == 7) attr = (uint8_t)((attr & 0x0F) << 4 | (attr >> 4));
            else if (a >= 30 && a <= 37) attr = (attr & 0xF8) | ansi_to_vga[a - 30];
            else if (a >= 90 && a <= 97) attr = (attr & 0xF0) | 0x08 | ansi_to_vga[a - 90];
            else if (a >= 40 && a <= 47) attr = (attr & 0x8F) | ansi_to_vga[a - 40] << 4;
            else if (a == 39) attr = (attr & 0xF0) | 0x07;
            else if (a == 49) attr &= 0x0F;
        }
        break;
    }
}

static void vga_putc(char c)
{
    if (esc_state == 1) {
        if (c == '[') { esc_state = 2; esc_nargs = 0; esc_priv = 0; esc_args[0] = 0; return; }
        esc_state = 0;
        return;
    }
    if (esc_state == 2) {
        if (c == '?') { esc_priv = 1; return; }
        if (c >= '0' && c <= '9') {
            if (esc_nargs == 0) { esc_nargs = 1; esc_args[0] = 0; }
            esc_args[esc_nargs - 1] = esc_args[esc_nargs - 1] * 10 + (c - '0');
            return;
        }
        if (c == ';') {
            if (esc_nargs == 0) { esc_nargs = 1; esc_args[0] = 0; }
            if (esc_nargs < 8) esc_args[esc_nargs++] = 0;
            return;
        }
        csi_dispatch(c);
        esc_state = 0;
        return;
    }
    switch (c) {
    case 033: esc_state = 1; return;
    case '\n': wrap_pending = 0; cx = 0; cy++; break;
    case '\r': wrap_pending = 0; cx = 0; break;
    case '\b':
        if (wrap_pending) wrap_pending = 0;   /* back onto the last column */
        else if (cx > 0) cx--;
        break;
    case '\t':
        if (wrap_pending) break;
        cx = (cx + 8) & ~7;
        if (cx >= VGA_W) cx = VGA_W - 1;
        break;
    case '\a': break;
    default:
        if ((uint8_t)c < 32) break;
        /* VT100-style deferred wrap: writing the last column doesn't move to
         * the next line until another printable character arrives. */
        if (wrap_pending) {
            wrap_pending = 0;
            cx = 0;
            if (++cy >= VGA_H) scroll();
        }
        vga[cy * VGA_W + cx] = (uint16_t)attr << 8 | (uint8_t)c;
        if (cx == VGA_W - 1) wrap_pending = 1;
        else cx++;
    }
    if (cy >= VGA_H) scroll();
}

void console_putc(char c)
{
    vga_putc(c);
    if (c == '\n') serial_putc('\r');
    serial_putc(c);
}

void console_write(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) console_putc(s[i]);
    hw_cursor();
}

void serial_init(void)
{
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);   /* 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);   /* 8N1 */
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
    if (inb(COM1 + 5) == 0xFF) return;  /* no UART */
    serial_ok = 1;
    outb(COM1 + 1, 0x01);   /* RX interrupt */
}

void serial_irq(void)
{
    while (inb(COM1 + 5) & 1) {
        char c = (char)inb(COM1);
        if (c == '\r') c = '\n';
        else if (c == 0x7f) c = '\b';
        tty_input(c);
    }
}

void console_init(void)
{
    cx = cy = 0;
    attr = 0x07;
    clear_range(0, VGA_W * VGA_H);
    hw_cursor();
}
