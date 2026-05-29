#ifndef TLB_WALKER_H
#define TLB_WALKER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define PAGE_SHIFT      12
#define PAGE_SIZE       (1ul << PAGE_SHIFT)
#define HUGE_SHIFT      21
#define HUGE_SIZE       (1ul << HUGE_SHIFT)

#define PTE_PRESENT     (1ul << 0)
#define PTE_WRITABLE    (1ul << 1)
#define PTE_USER        (1ul << 2)
#define PTE_ACCESSED    (1ul << 5)
#define PTE_DIRTY       (1ul << 6)
#define PTE_HUGE        (1ul << 7)
#define PTE_NX          (1ul << 63)
#define PTE_ADDR_MASK   0x000FFFFFFFFFF000ul

typedef uint64_t pte_t;

typedef struct PhysAllocator PhysAllocator;
typedef struct AddressSpace  AddressSpace;
typedef struct TLB           TLB;

typedef struct {
    uint64_t hits;
    uint64_t misses;
    uint64_t faults;
} TLBStats;

PhysAllocator *phys_alloc_create(size_t num_pages);
void           phys_alloc_destroy(PhysAllocator *a);
void          *phys_alloc_page(PhysAllocator *a);
uint64_t       phys_addr(PhysAllocator *a, void *virt);

AddressSpace  *addrspace_create(PhysAllocator *a);
void           addrspace_destroy(AddressSpace *as);
void           addrspace_map(AddressSpace *as, uint64_t va,
                             uint64_t pa, uint64_t flags);

TLB           *tlb_create(size_t num_entries);
void           tlb_destroy(TLB *tlb);
void           tlb_flush(TLB *tlb);

uint64_t       translate(AddressSpace *as, TLB *tlb,
                         uint64_t va, bool write);
TLBStats       tlb_stats(const TLB *tlb);

void           tlb_bench_run(AddressSpace *as, TLB *tlb,
                             uint64_t base_va, size_t n_pages,
                             int iterations, unsigned seed);
void           tlb_bench_print(const TLBStats *s, size_t n_pages,
                               size_t tlb_entries);

#endif
