#include "tlb_walker.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>

#define PGD_SHIFT      39
#define PUD_SHIFT      30
#define PMD_SHIFT      21
#define PT_SHIFT       12
#define PT_INDEX_MASK  0x1FFul

typedef struct { pte_t entries[512]; } PageTable;

struct PhysAllocator {
    uint8_t (*pool)[PAGE_SIZE];
    size_t   capacity;
    size_t   next;
};

struct AddressSpace {
    PageTable     *pgd;
    uint64_t       cr3;
    PhysAllocator *alloc;
};

typedef struct {
    uint64_t vpn;
    pte_t    pte;
    bool     huge;
    bool     valid;
    bool     use_bit;
} TLBEntry;

struct TLB {
    TLBEntry *entries;
    size_t    capacity;
    size_t    clock_hand;
    uint64_t  hits;
    uint64_t  misses;
};

PhysAllocator *phys_alloc_create(size_t num_pages)
{
    PhysAllocator *a = malloc(sizeof *a);
    if (!a) return NULL;
    a->pool = aligned_alloc(PAGE_SIZE, sizeof(*a->pool) * num_pages);
    if (!a->pool) { free(a); return NULL; }
    a->capacity = num_pages;
    a->next     = 0;
    return a;
}

void phys_alloc_destroy(PhysAllocator *a)
{
    if (a) { free(a->pool); free(a); }
}

void *phys_alloc_page(PhysAllocator *a)
{
    assert(a->next < a->capacity);
    void *p = a->pool[a->next++];
    memset(p, 0, PAGE_SIZE);
    return p;
}

uint64_t phys_addr(PhysAllocator *a, void *virt)
{
    return (uint64_t)((uint8_t *)virt - (uint8_t *)a->pool);
}

static PageTable *pa_to_pt(PhysAllocator *a, uint64_t pa)
{
    return (PageTable *)(a->pool + pa / PAGE_SIZE);
}

static PageTable *pte_deref(PhysAllocator *a, pte_t e)
{
    if (!(e & PTE_PRESENT)) return NULL;
    return pa_to_pt(a, e & PTE_ADDR_MASK);
}

static PageTable *ensure_child(PhysAllocator *a, pte_t *entry)
{
    if (!(*entry & PTE_PRESENT)) {
        void *pg = phys_alloc_page(a);
        *entry = phys_addr(a, pg) | PTE_PRESENT | PTE_WRITABLE | PTE_USER;
    }
    return pte_deref(a, *entry);
}

AddressSpace *addrspace_create(PhysAllocator *a)
{
    AddressSpace *as = malloc(sizeof *as);
    if (!as) return NULL;
    as->pgd   = phys_alloc_page(a);
    as->cr3   = phys_addr(a, as->pgd);
    as->alloc = a;
    return as;
}

void addrspace_destroy(AddressSpace *as)
{
    free(as);
}

void addrspace_map(AddressSpace *as, uint64_t va, uint64_t pa, uint64_t flags)
{
    PhysAllocator *a    = as->alloc;
    size_t pgd_i = (va >> PGD_SHIFT) & PT_INDEX_MASK;
    size_t pud_i = (va >> PUD_SHIFT) & PT_INDEX_MASK;
    size_t pmd_i = (va >> PMD_SHIFT) & PT_INDEX_MASK;
    size_t pt_i  = (va >> PT_SHIFT)  & PT_INDEX_MASK;

    PageTable *pud = ensure_child(a, &as->pgd->entries[pgd_i]);
    PageTable *pmd = ensure_child(a, &pud->entries[pud_i]);
    PageTable *pt  = ensure_child(a, &pmd->entries[pmd_i]);

    pt->entries[pt_i] = (pa & PTE_ADDR_MASK) | flags | PTE_PRESENT;
}

TLB *tlb_create(size_t num_entries)
{
    TLB *t = malloc(sizeof *t);
    if (!t) return NULL;
    t->entries    = calloc(num_entries, sizeof(TLBEntry));
    t->capacity   = num_entries;
    t->clock_hand = 0;
    t->hits       = 0;
    t->misses     = 0;
    return t;
}

void tlb_destroy(TLB *t)
{
    if (t) { free(t->entries); free(t); }
}

void tlb_flush(TLB *tlb)
{
    memset(tlb->entries, 0, sizeof(TLBEntry) * tlb->capacity);
    tlb->clock_hand = 0;
}

TLBStats tlb_stats(const TLB *tlb)
{
    return (TLBStats){ tlb->hits, tlb->misses, 0 };
}

static TLBEntry *tlb_lookup(TLB *tlb, uint64_t va, bool *is_huge)
{
    uint64_t vpn  = va >> PAGE_SHIFT;
    uint64_t hvpn = va >> HUGE_SHIFT;

    for (size_t i = 0; i < tlb->capacity; ++i) {
        TLBEntry *e = &tlb->entries[i];
        if (!e->valid) continue;
        if (e->huge  && e->vpn == hvpn) { e->use_bit = true; *is_huge = true;  tlb->hits++; return e; }
        if (!e->huge && e->vpn == vpn)  { e->use_bit = true; *is_huge = false; tlb->hits++; return e; }
    }
    tlb->misses++;
    return NULL;
}

static void tlb_insert(TLB *tlb, uint64_t va, pte_t pte, bool huge)
{
    for (;;) {
        TLBEntry *e = &tlb->entries[tlb->clock_hand];
        tlb->clock_hand = (tlb->clock_hand + 1) % tlb->capacity;
        if (!e->valid || !e->use_bit) {
            e->vpn     = huge ? (va >> HUGE_SHIFT) : (va >> PAGE_SHIFT);
            e->pte     = pte;
            e->huge    = huge;
            e->valid   = true;
            e->use_bit = false;
            return;
        }
        e->use_bit = false;
    }
}

static uint64_t page_walk(AddressSpace *as, uint64_t va,
                          bool write, bool *is_huge_out)
{
    PhysAllocator *a    = as->alloc;
    size_t pgd_i = (va >> PGD_SHIFT) & PT_INDEX_MASK;
    size_t pud_i = (va >> PUD_SHIFT) & PT_INDEX_MASK;
    size_t pmd_i = (va >> PMD_SHIFT) & PT_INDEX_MASK;
    size_t pt_i  = (va >> PT_SHIFT)  & PT_INDEX_MASK;

    pte_t *pgde = &as->pgd->entries[pgd_i];
    if (!(*pgde & PTE_PRESENT)) return UINT64_MAX;
    PageTable *pud = pte_deref(a, *pgde);
    if (!pud) return UINT64_MAX;

    pte_t *pude = &pud->entries[pud_i];
    if (!(*pude & PTE_PRESENT)) return UINT64_MAX;
    PageTable *pmd = pte_deref(a, *pude);
    if (!pmd) return UINT64_MAX;

    pte_t *pmde = &pmd->entries[pmd_i];
    if (!(*pmde & PTE_PRESENT)) return UINT64_MAX;

    if (*pmde & PTE_HUGE) {
        if (write && !(*pmde & PTE_WRITABLE)) return UINT64_MAX;
        *pmde |= PTE_ACCESSED | (write ? PTE_DIRTY : 0);
        *is_huge_out = true;
        return (*pmde & 0x000FFFFFFFE00000ul) + (va & (HUGE_SIZE - 1));
    }

    PageTable *pt = pte_deref(a, *pmde);
    if (!pt) return UINT64_MAX;

    pte_t *pte = &pt->entries[pt_i];
    if (!(*pte & PTE_PRESENT))              return UINT64_MAX;
    if (write && !(*pte & PTE_WRITABLE))    return UINT64_MAX;

    *pte |= PTE_ACCESSED | (write ? PTE_DIRTY : 0);
    *is_huge_out = false;
    return (*pte & PTE_ADDR_MASK) + (va & (PAGE_SIZE - 1));
}

uint64_t translate(AddressSpace *as, TLB *tlb, uint64_t va, bool write)
{
    bool      is_huge = false;
    TLBEntry *e       = tlb_lookup(tlb, va, &is_huge);

    if (e) {
        uint64_t offset = is_huge ? (va & (HUGE_SIZE - 1)) : (va & (PAGE_SIZE - 1));
        return (e->pte & PTE_ADDR_MASK) + offset;
    }

    uint64_t pa = page_walk(as, va, write, &is_huge);
    if (pa == UINT64_MAX) return UINT64_MAX;

    uint64_t base_va  = is_huge ? (va & ~(HUGE_SIZE - 1)) : (va & ~(PAGE_SIZE - 1));
    uint64_t base_pa  = is_huge ? (pa & ~(HUGE_SIZE - 1)) : (pa & ~(PAGE_SIZE - 1));
    uint64_t synth    = base_pa | PTE_PRESENT | PTE_WRITABLE | (is_huge ? PTE_HUGE : 0);

    tlb_insert(tlb, base_va, synth, is_huge);
    return pa;
}

void tlb_bench_run(AddressSpace *as, TLB *tlb,
                   uint64_t base_va, size_t n_pages,
                   int iterations, unsigned seed)
{
    srand(seed);
    for (int i = 0; i < iterations; ++i) {
        uint64_t va = base_va
                    + (uint64_t)(rand() % (int)n_pages) * PAGE_SIZE
                    + (uint64_t)(rand() % (int)PAGE_SIZE);
        translate(as, tlb, va, (bool)(rand() & 1));
    }
}

void tlb_bench_print(const TLBStats *s, size_t n_pages, size_t tlb_entries)
{
    uint64_t total = s->hits + s->misses;
    printf("soft-tlb-walker: 4-level page-table + clock-TLB simulation\n\n");
    printf("  pages mapped  : %zu  (4 KiB each)\n", n_pages);
    printf("  TLB entries   : %zu\n",                tlb_entries);
    printf("  TLB hits      : %llu\n",  (unsigned long long)s->hits);
    printf("  TLB misses    : %llu\n",  (unsigned long long)s->misses);
    printf("  page faults   : %llu\n",  (unsigned long long)s->faults);
    printf("  hit rate      : %.2f%%\n", total ? 100.0 * (double)s->hits / (double)total : 0.0);
}
