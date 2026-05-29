# soft-tlb-walker

Simulation of an x86-64-style 4-level page table (PGD → PUD → PMD → PTE) backed by a bump-allocator physical memory pool, with a fully-associative software TLB using clock-based second-chance eviction and support for 2 MiB huge pages.

---

## Virtual Address Breakdown

```
 63        48 47    39 38    30 29    21 20    12 11        0
┌───────────┬────────┬────────┬────────┬────────┬───────────┐
│  (unused) │  PGD   │  PUD   │  PMD   │   PT   │  offset   │
│  16 bits  │ 9 bits │ 9 bits │ 9 bits │ 9 bits │  12 bits  │
└───────────┴────────┴────────┴────────┴────────┴───────────┘
                ↓        ↓        ↓        ↓
              [511]    [511]    [511]    [511]   → 4 KiB page
                                  └── if PTE_HUGE → 2 MiB page (skip PT level)
```

Each index is 9 bits → 512 entries per table × 8 bytes/entry = 4 096 bytes = one physical page per table.

---

## 4-Level Page Walk

```
CR3 (physical base of PGD)
  │
  ▼
┌──────────┐   PGD[va[47:39]]
│   PGD    │ ──────────────────→  present? ──→ fault
│ 512 PTEs │                           │
└──────────┘                      PTE_PRESENT set
                                       │
                                       ▼
                                  ┌──────────┐   PUD[va[38:30]]
                                  │   PUD    │ ──────────────────→  fault
                                  │ 512 PTEs │
                                  └──────────┘
                                       │
                                       ▼
                                  ┌──────────┐   PMD[va[29:21]]
                                  │   PMD    │
                                  │ 512 PTEs │
                                  └──────────┘
                                       │
                              PTE_HUGE?├──────────────────────────┐
                                 No    │                          │ Yes
                                       ▼                          ▼
                                  ┌──────────┐         PA = PMD_addr
                                  │    PT    │              + va[20:0]
                                  │ 512 PTEs │         (2 MiB huge page)
                                  └──────────┘
                                       │
                                  PT[va[20:12]]
                                       │
                                       ▼
                              PA = PTE_addr + va[11:0]
                                  (4 KiB page)
```

---

## TLB Architecture

The TLB is fully-associative with `N` entries (default 64). Each entry caches one translation. Eviction uses the **clock (second-chance)** algorithm: a rotating hand scans entries; any entry with `use_bit=1` gets its bit cleared and is given a second chance; the first entry with `use_bit=0` is evicted.

### TLB Entry

```
┌──────────┬──────────┬──────────┬──────────┬──────────┐
│   vpn    │   pte    │  huge    │  valid   │ use_bit  │
│ 64 bits  │ 64 bits  │  bool    │  bool    │  bool    │
└──────────┴──────────┴──────────┴──────────┴──────────┘
  VA >> 12             cached           second-chance
  (or >>21             translation      eviction flag
  for huge)
```

### Translation Flow

```
translate(va, write)
       │
       ▼
  tlb_lookup(va)
       │
  ┌────┴────┐
  │  HIT    │  tlb.hits++
  │         │  return pte_addr + offset
  └────┬────┘
       │ MISS  tlb.misses++
       ▼
  page_walk(as, va, write)
       │
  ┌────┴────┐
  │  FAULT  │  return UINT64_MAX
  └────┬────┘
       │ OK
       ▼
  tlb_insert(va, synth_pte, is_huge)
       │
  clock_evict → overwrite victim entry
       │
       ▼
  return physical_address
```

---

## Clock Eviction

```
TLB entries (64 slots):

  [0] use=1   ←── clock_hand
  [1] use=1
  [2] use=0   ←── first candidate
  [3] use=1
  ...

Step 1: entry[0].use=1 → clear to 0, advance hand
Step 2: entry[1].use=1 → clear to 0, advance hand
Step 3: entry[2].use=0 → EVICT, install new translation, hand advances past it
```

On a hot working set every entry gets a `use_bit` set on access, so the clock approximates LRU without the overhead of a sorted list.

---

## PTE Flag Bits

```
Bit   Name          Meaning
───   ────          ───────
 0    PTE_PRESENT   entry is valid
 1    PTE_WRITABLE  write permission
 2    PTE_USER      user-mode accessible
 5    PTE_ACCESSED  set on any access (by page_walk)
 6    PTE_DIRTY     set on write access
 7    PTE_HUGE      PMD maps 2 MiB directly (no PT level)
63    PTE_NX        no-execute (defined, not enforced in sim)

[51:12]  Physical address of next-level table or page frame
```

---

## Physical Memory Allocator

```
g_phys_pool[0..N-1]   (N × 4096 byte pages, pool-aligned)
│
├─ [0]  ←── PGD for address space 0
├─ [1]  ←── PUD allocated on first map_page call
├─ [2]  ←── PMD
├─ [3]  ←── PT
├─ [4]  ←── page frame for VA 0x400000
├─ [5]  ←── page frame for VA 0x401000
│   ...
└─ [N]  ←── bump pointer (next free)

phys_addr(ptr) = (uint8_t*)ptr − (uint8_t*)pool   (identity map)
```

Allocation is a single bump-pointer increment. There is no free; the pool is destroyed with `phys_alloc_destroy`.

---

## API

```c
// Physical allocator
PhysAllocator *phys_alloc_create(size_t num_pages);
void           phys_alloc_destroy(PhysAllocator *a);
void          *phys_alloc_page(PhysAllocator *a);
uint64_t       phys_addr(PhysAllocator *a, void *virt);

// Address space
AddressSpace  *addrspace_create(PhysAllocator *a);
void           addrspace_destroy(AddressSpace *as);
void           addrspace_map(AddressSpace *as, uint64_t va,
                             uint64_t pa, uint64_t flags);

// TLB
TLB           *tlb_create(size_t num_entries);
void           tlb_destroy(TLB *tlb);
void           tlb_flush(TLB *tlb);
uint64_t       translate(AddressSpace *as, TLB *tlb,
                         uint64_t va, bool write);
TLBStats       tlb_stats(const TLB *tlb);

// Benchmark
void tlb_bench_run(AddressSpace *as, TLB *tlb,
                   uint64_t base_va, size_t n_pages,
                   int iterations, unsigned seed);
void tlb_bench_print(const TLBStats *s, size_t n_pages,
                     size_t tlb_entries);
```

---

## Build

```sh
gcc -O2 -std=c11 tlb_walker.c main.c -o soft-tlb-walker
```

---

## Sample Output

```
soft-tlb-walker: 4-level page-table + clock-TLB simulation

  pages mapped  : 256  (4 KiB each)
  TLB entries   : 64
  TLB hits      : 24833
  TLB misses    : 75167
  page faults   : 0
  hit rate      : 24.83%
```

Hit rate is ~25% because the random-access workload spans 256 pages against a 64-entry TLB — a working-set-to-TLB ratio of 4:1, which matches the theoretical maximum hit rate under uniform random access.

---

## File Structure

```
soft-tlb-walker/
├── tlb_walker.h    ← public API (opaque handles, PTE flags, stats)
├── tlb_walker.c    ← page table, TLB, clock eviction, page walker
└── main.c          ← maps 256 pages, runs 100K random translations
```
