/* Physical frame allocator (bitmap) and paging / address spaces.
 *
 * Layout: 0..1 GiB is identity-mapped in every address space with 4 MiB
 * supervisor-only pages (PSE), so the kernel can reach any frame through its
 * physical address. User space lives in 1 GiB..3 GiB with 4 KiB pages.
 */
#include "kernel.h"

#define MAX_FRAMES (KERNEL_MAP_TOP / PAGE_SIZE)

static uint32_t bitmap[MAX_FRAMES / 32];
static uint32_t total_frames, free_frames, search_hint;
uint32_t *kernel_pd;

static inline void bit_set(uint32_t f) { bitmap[f >> 5] |= 1u << (f & 31); }
static inline void bit_clr(uint32_t f) { bitmap[f >> 5] &= ~(1u << (f & 31)); }
static inline int bit_test(uint32_t f) { return bitmap[f >> 5] >> (f & 31) & 1; }

static void free_range(uint32_t base, uint32_t end)
{
    if (base < 0x100000) base = 0x100000;
    if (end > KERNEL_MAP_TOP) end = KERNEL_MAP_TOP;
    base = (base + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    end &= ~(PAGE_SIZE - 1);
    for (uint32_t a = base; a < end; a += PAGE_SIZE) {
        uint32_t f = a / PAGE_SIZE;
        if (bit_test(f)) { bit_clr(f); free_frames++; total_frames++; }
    }
}

static void reserve_range(uint32_t base, uint32_t end)
{
    for (uint32_t a = base & ~(PAGE_SIZE - 1); a < end && a < KERNEL_MAP_TOP; a += PAGE_SIZE) {
        uint32_t f = a / PAGE_SIZE;
        if (!bit_test(f)) { bit_set(f); free_frames--; total_frames--; }
    }
}

void pmm_init(mb_info_t *mb, uint32_t reserved_end)
{
    memset(bitmap, 0xFF, sizeof bitmap);
    if (mb && (mb->flags & 0x40) && mb->mmap_length) {
        uint32_t p = mb->mmap_addr, end = mb->mmap_addr + mb->mmap_length;
        while (p < end) {
            mb_mmap_t *e = (mb_mmap_t *)p;
            if (e->type == 1 && e->base_hi == 0) {
                uint32_t b = e->base_lo;
                uint32_t l = e->len_hi ? 0xFFFFFFFFu - b : e->len_lo;
                uint32_t top = b + l < b ? 0xFFFFFFFFu : b + l;
                free_range(b, top);
            }
            p += e->size + 4;
        }
    } else if (mb && (mb->flags & 1)) {
        free_range(0x100000, 0x100000 + mb->mem_upper * 1024);
    } else {
        free_range(0x100000, 32 * 1024 * 1024);   /* assume 32 MiB */
    }
    reserve_range(0x100000, reserved_end);
    search_hint = 0x100000 / PAGE_SIZE;
}

uint32_t pmm_alloc(void)
{
    if (!free_frames) return 0;
    for (uint32_t n = 0; n < MAX_FRAMES; n++) {
        uint32_t f = search_hint + n;
        if (f >= MAX_FRAMES) f -= MAX_FRAMES;
        if (bitmap[f >> 5] == 0xFFFFFFFFu) { n += 31 - (f & 31); continue; }
        if (!bit_test(f)) {
            bit_set(f);
            free_frames--;
            search_hint = f + 1;
            uint32_t pa = f * PAGE_SIZE;
            memset((void *)pa, 0, PAGE_SIZE);
            return pa;
        }
    }
    return 0;
}

void pmm_free(uint32_t pa)
{
    uint32_t f = pa / PAGE_SIZE;
    if (f >= MAX_FRAMES || !bit_test(f)) panic("pmm_free: bad frame %x", pa);
    bit_clr(f);
    free_frames++;
    if (f < search_hint) search_hint = f;
}

uint32_t pmm_free_kb(void) { return free_frames * 4; }
uint32_t pmm_total_kb(void) { return total_frames * 4; }

void paging_init(void)
{
    kernel_pd = (uint32_t *)pmm_alloc();
    if (!kernel_pd) panic("no memory for page directory");
    for (uint32_t i = 0; i < KERNEL_MAP_TOP >> 22; i++)
        kernel_pd[i] = (i << 22) | PG_PS | PG_WRITE | PG_PRESENT;
    uint32_t cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    cr4 |= 0x10;   /* PSE */
    __asm__ volatile("mov %0,%%cr4" :: "r"(cr4));
    write_cr3((uint32_t)kernel_pd);
    uint32_t cr0;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    cr0 |= 0x80000000u;   /* PG */
    cr0 &= ~(1u << 16);   /* WP off: kernel may write user pages freely */
    __asm__ volatile("mov %0,%%cr0" :: "r"(cr0));
}

uint32_t *pd_create(void)
{
    uint32_t *pd = (uint32_t *)pmm_alloc();
    if (!pd) return NULL;
    for (uint32_t i = 0; i < KERNEL_MAP_TOP >> 22; i++) pd[i] = kernel_pd[i];
    return pd;
}

static uint32_t *get_pte(uint32_t *pd, uint32_t va, int create)
{
    uint32_t pdi = va >> 22;
    if (!(pd[pdi] & PG_PRESENT)) {
        if (!create) return NULL;
        uint32_t t = pmm_alloc();
        if (!t) return NULL;
        pd[pdi] = t | PG_USER | PG_WRITE | PG_PRESENT;
    }
    if (pd[pdi] & PG_PS) return NULL;
    uint32_t *pt = (uint32_t *)(pd[pdi] & ~0xFFFu);
    return &pt[(va >> 12) & 1023];
}

int map_user_page(uint32_t *pd, uint32_t va)
{
    va &= ~(PAGE_SIZE - 1);
    if (va < USER_BASE || va >= USER_TOP) return -EFAULT;
    uint32_t *pte = get_pte(pd, va, 1);
    if (!pte) return -ENOMEM;
    if (*pte & PG_PRESENT) return 0;
    uint32_t f = pmm_alloc();
    if (!f) return -ENOMEM;
    *pte = f | PG_USER | PG_WRITE | PG_PRESENT;
    return 0;
}

uint32_t virt_to_phys(uint32_t *pd, uint32_t va)
{
    uint32_t pde = pd[va >> 22];
    if (!(pde & PG_PRESENT)) return 0;
    if (pde & PG_PS) return (pde & 0xFFC00000u) | (va & 0x3FFFFF);
    uint32_t *pt = (uint32_t *)(pde & ~0xFFFu);
    uint32_t pte = pt[(va >> 12) & 1023];
    if (!(pte & PG_PRESENT)) return 0;
    return (pte & ~0xFFFu) | (va & 0xFFF);
}

int copy_to_pd(uint32_t *pd, uint32_t va, const void *src, uint32_t n)
{
    const uint8_t *s = src;
    while (n) {
        uint32_t pa = virt_to_phys(pd, va);
        if (!pa) return -EFAULT;
        uint32_t chunk = PAGE_SIZE - (va & 0xFFF);
        if (chunk > n) chunk = n;
        memcpy((void *)pa, s, chunk);
        s += chunk; va += chunk; n -= chunk;
    }
    return 0;
}

uint32_t *pd_clone(uint32_t *src)
{
    uint32_t *pd = pd_create();
    if (!pd) return NULL;
    for (uint32_t i = USER_BASE >> 22; i < USER_TOP >> 22; i++) {
        if (!(src[i] & PG_PRESENT)) continue;
        uint32_t *spt = (uint32_t *)(src[i] & ~0xFFFu);
        uint32_t t = pmm_alloc();
        if (!t) goto oom;
        pd[i] = t | PG_USER | PG_WRITE | PG_PRESENT;
        uint32_t *dpt = (uint32_t *)t;
        for (int j = 0; j < 1024; j++) {
            if (!(spt[j] & PG_PRESENT)) continue;
            uint32_t f = pmm_alloc();
            if (!f) goto oom;
            memcpy((void *)f, (void *)(spt[j] & ~0xFFFu), PAGE_SIZE);
            dpt[j] = f | (spt[j] & 0xFFF);
        }
    }
    return pd;
oom:
    pd_destroy(pd);
    return NULL;
}

void pd_free_user(uint32_t *pd)
{
    for (uint32_t i = USER_BASE >> 22; i < USER_TOP >> 22; i++) {
        if (!(pd[i] & PG_PRESENT)) continue;
        uint32_t *pt = (uint32_t *)(pd[i] & ~0xFFFu);
        for (int j = 0; j < 1024; j++)
            if (pt[j] & PG_PRESENT) pmm_free(pt[j] & ~0xFFFu);
        pmm_free((uint32_t)pt);
        pd[i] = 0;
    }
}

void pd_destroy(uint32_t *pd)
{
    if (!pd || pd == kernel_pd) return;
    pd_free_user(pd);
    pmm_free((uint32_t)pd);
}

uint32_t pd_user_pages(uint32_t *pd)
{
    uint32_t n = 0;
    for (uint32_t i = USER_BASE >> 22; i < USER_TOP >> 22; i++) {
        if (!(pd[i] & PG_PRESENT)) continue;
        uint32_t *pt = (uint32_t *)(pd[i] & ~0xFFFu);
        for (int j = 0; j < 1024; j++) if (pt[j] & PG_PRESENT) n++;
    }
    return n;
}
