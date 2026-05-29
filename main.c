#include "tlb_walker.h"
#include <stdlib.h>

#define PHYS_POOL_PAGES 8192
#define TLB_ENTRIES     64
#define BASE_VA         0x0000000000400000ul
#define N_PAGES         256
#define ITERATIONS      100000

int main(void)
{
    PhysAllocator *alloc = phys_alloc_create(PHYS_POOL_PAGES);
    AddressSpace  *as    = addrspace_create(alloc);
    TLB           *tlb   = tlb_create(TLB_ENTRIES);

    for (size_t i = 0; i < N_PAGES; ++i) {
        void    *pg = phys_alloc_page(alloc);
        uint64_t pa = phys_addr(alloc, pg);
        addrspace_map(as, BASE_VA + i * PAGE_SIZE, pa, PTE_WRITABLE | PTE_USER);
    }

    tlb_bench_run(as, tlb, BASE_VA, N_PAGES, ITERATIONS, 42);

    TLBStats s = tlb_stats(tlb);
    tlb_bench_print(&s, N_PAGES, TLB_ENTRIES);

    tlb_destroy(tlb);
    addrspace_destroy(as);
    phys_alloc_destroy(alloc);
    return 0;
}
