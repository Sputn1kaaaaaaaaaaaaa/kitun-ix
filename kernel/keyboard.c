/* PS/2 keyboard driver: scancode set 1, US layout. */
#include "kernel.h"

static const char keymap[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=', '\b',
    '\t', 'q','w','e','r','t','y','u','i','o','p','[',']','\n',
    0, 'a','s','d','f','g','h','j','k','l',';','\'','`',
    0, '\\','z','x','c','v','b','n','m',',','.','/', 0,
    '*', 0, ' ',
};

static const char keymap_shift[128] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+', '\b',
    '\t', 'Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
    0, 'A','S','D','F','G','H','J','K','L',':','"','~',
    0, '|','Z','X','C','V','B','N','M','<','>','?', 0,
    '*', 0, ' ',
};

static int shift, ctrl, alt, caps, e0;

static void kbd_irq(regs_t *r)
{
    (void)r;
    uint8_t sc = inb(0x60);
    if (sc == 0xE0) { e0 = 1; return; }
    int release = sc & 0x80;
    sc &= 0x7F;

    if (e0) {
        e0 = 0;
        if (sc == 0x1D) { ctrl = !release; return; }
        if (sc == 0x38) { alt = !release; return; }
        if (release) return;
        switch (sc) {   /* arrows and friends -> VT100 sequences */
        case 0x48: tty_input_str("\033[A"); return;
        case 0x50: tty_input_str("\033[B"); return;
        case 0x4D: tty_input_str("\033[C"); return;
        case 0x4B: tty_input_str("\033[D"); return;
        case 0x47: tty_input_str("\033[H"); return;
        case 0x4F: tty_input_str("\033[F"); return;
        case 0x53: tty_input_str("\033[3~"); return;
        case 0x49: tty_input_str("\033[5~"); return;
        case 0x51: tty_input_str("\033[6~"); return;
        case 0x1C: tty_input('\n'); return;
        case 0x35: tty_input('/'); return;
        }
        return;
    }

    switch (sc) {
    case 0x2A: case 0x36: shift = !release; return;
    case 0x1D: ctrl = !release; return;
    case 0x38: alt = !release; return;
    case 0x3A: if (!release) caps = !caps; return;
    }
    if (release || sc >= 128) return;

    char c = shift ? keymap_shift[sc] : keymap[sc];
    if (!c) return;
    if (caps && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c ^= 0x20;
    if (ctrl) {
        if (c >= 'a' && c <= 'z') c = c - 'a' + 1;
        else if (c >= 'A' && c <= 'Z') c = c - 'A' + 1;
        else return;
    }
    tty_input(c);
}

void keyboard_init(void)
{
    while (inb(0x64) & 1) inb(0x60);   /* flush */
    irq_install(1, kbd_irq);
}
