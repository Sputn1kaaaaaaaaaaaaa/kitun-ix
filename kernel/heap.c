/* Kernel heap: first-fit free list with splitting and coalescing. */
#include "kernel.h"

typedef struct hblk {
    uint32_t size;          /* payload size */
    uint32_t free;
    struct hblk *next, *prev;
} hblk_t;

static hblk_t *heap_head;
static uint32_t h_total, h_used;

void heap_init(uint32_t start, uint32_t size)
{
    start = (start + 15) & ~15u;
    heap_head = (hblk_t *)start;
    heap_head->size = size - sizeof(hblk_t);
    heap_head->free = 1;
    heap_head->next = heap_head->prev = NULL;
    h_total = size;
    h_used = 0;
}

void *kmalloc(size_t n)
{
    if (n == 0) n = 1;
    n = (n + 15) & ~15u;
    for (hblk_t *b = heap_head; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(hblk_t) + 32) {
            hblk_t *nb = (hblk_t *)((uint8_t *)(b + 1) + n);
            nb->size = b->size - n - sizeof(hblk_t);
            nb->free = 1;
            nb->next = b->next;
            nb->prev = b;
            if (b->next) b->next->prev = nb;
            b->next = nb;
            b->size = n;
        }
        b->free = 0;
        h_used += b->size + sizeof(hblk_t);
        return b + 1;
    }
    return NULL;
}

void *kzalloc(size_t n)
{
    void *p = kmalloc(n);
    if (p) memset(p, 0, n);
    return p;
}

void kfree(void *p)
{
    if (!p) return;
    hblk_t *b = (hblk_t *)p - 1;
    if (b->free) panic("kfree: double free of %p", p);
    b->free = 1;
    h_used -= b->size + sizeof(hblk_t);
    if (b->next && b->next->free) {
        b->size += sizeof(hblk_t) + b->next->size;
        b->next = b->next->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && b->prev->free) {
        hblk_t *pb = b->prev;
        pb->size += sizeof(hblk_t) + b->size;
        pb->next = b->next;
        if (pb->next) pb->next->prev = pb;
    }
}

void *krealloc(void *p, size_t n)
{
    if (!p) return kmalloc(n);
    hblk_t *b = (hblk_t *)p - 1;
    if (b->size >= n) return p;
    void *np = kmalloc(n);
    if (!np) return NULL;
    memcpy(np, p, b->size);
    kfree(p);
    return np;
}

uint32_t heap_used(void) { return h_used; }
uint32_t heap_total(void) { return h_total; }
