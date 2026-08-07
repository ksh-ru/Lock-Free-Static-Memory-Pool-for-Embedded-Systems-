[English](./README.md) | [繁體中文](./README.zh-TW.md)

# Lock-Free Static Memory Pool for Embedded Systems

![CI](https://github.com/ksh-ru/Lock-Free-Static-Memory-Pool-for-Embedded-Systems-/actions/workflows/ci.yml/badge.svg)

## Scenario Setup

Simulates a microcontroller (MCU) environment on Windows. OS calls such as `malloc` or `new` are strictly prohibited at runtime. Objects of this type must be declared globally or as static.

## Core Features and Specifications

* **Static Pre-allocation**: Uses `std::array<uint8_t, POOL_SIZE>` as the underlying storage to ensure zero system call latency.
* **Fixed-size Block Management**: Configurable pool dimensions with strict O(1) time complexity for allocation and deallocation.
* **Intrusive Free List**: Embeds the index of the "next free block" inside unused memory blocks, incurring zero memory overhead for tracking data structures.
* **Enforced Memory Alignment**: Interfaces ensure returned addresses are 4-byte or 8-byte aligned to meet strict hardware requirements (e.g. ARM Cortex-M).
* **Lock-Free Concurrency Control**: Uses C++11 `<atomic>` primitives (CAS — Compare-And-Swap) to protect the free list, ensuring thread safety under multithreaded conditions (simulating hardware interrupts).

## Quick Start

```cpp
#include "MemoryPool.hpp"

// The pool must be declared global or static (a large array cannot fit on the stack)
static MemoryPool<1024, 32> pool;   // 1024 bytes split into 32 blocks, 32 bytes each.
                                    // Customizable: MemoryPool<POOL_SIZE, BLOCK_SIZE>

int main() {
    // Option 1: RAII (recommended)
    auto p = makeUnique<MyClass>(pool, arg1, arg2);
    if (!p) { /* pool exhausted */ }
    // Destructs and returns the block automatically when leaving scope

    // Option 2: manual management
    void* mem = pool.allocate();
    if (mem == nullptr) { /* pool exhausted */ }
    pool.deallocate(mem);
}
```

### MemoryPool&lt;POOL_SIZE, BLOCK_SIZE&gt;

| Signature | Description | Remarks |
| --- | --- | --- |
| `void* allocate() noexcept` | Acquires a block | Returns `nullptr` when exhausted, never throws. O(1), thread-safe |
| `void deallocate(void* p) noexcept` | Returns a block | `nullptr` is a no-op. Passing a pointer not owned by this pool is UB |
| `static constexpr size_t capacity()` | Total block count | Compile-time constant |
| `static constexpr size_t blocksize()` | Bytes per block | Compile-time constant |
| `size_t used() const noexcept` | Currently allocated blocks | Snapshot, diagnostic use only |
| `size_t available() const noexcept` | Remaining blocks | Snapshot, diagnostic use only |
| `size_t peakUsage() const noexcept` | Peak historical allocation count | Monotonically increasing |

```cpp
// WRONG: used() is a snapshot; another thread can preempt between the check and the allocation
if (pool.available() > 0) {
    void* p = pool.allocate();
    *p = ...;              // p might be nullptr
}

// CORRECT: checking the return value of allocate() is the only reliable way
void* p = pool.allocate();
if (p != nullptr) { ... }
```

### Utilities

| Signature | Description |
| --- | --- |
| `makeUnique<T>(pool, args...)` | Constructs an object of type T in the given pool and returns a `unique_ptr` that returns the block automatically. Returns a null pointer on pool exhaustion |
| `new (pool) T(args...)` | Placement new; constructs an object of type T in the given pool. Memory is reclaimed automatically if the constructor throws |

### Build and Test

| Target | Command |
| --- | --- |
| Build | `cmake -B build && cmake --build build` |
| Run tests | `cd build && ctest --output-on-failure` |
| Run benchmark | `cmake --build build --target benchmark && ./build/benchmark` |

### Compiler Flags by Target (manual build reference)

| Target | Flags |
| --- | --- |
| Functional testing | `-O0 -g -Wall -Wextra -Wshadow` |
| ThreadSanitizer (Linux only) | `-O1 -g -fsanitize=thread` |
| Benchmark | `-O2` |

## Architecture

```text
head (uint64_t):
┌────────────────────────┬──────────────┐
│   version  48 bits     │ index 16 bits│
└────────────────────────┴──────────────┘

arr: [ block0 ][ block1 ][ block2 ][ block3 ]
head -> idx 0 -next_index-> idx 1 -> ... -> NULL_IDX (0xFFFF)
        (An unused block stores the index of the next free block
         in its first 8 bytes, typed as std::atomic<uint64_t>)
```

## Memory Order Analysis

| Operation | Order | Rationale |
| --- | --- | --- |
| Initial load in `allocate` | `acquire` | Pairs with the `release` in `deallocate`; the loaded node's `next_index` is read afterwards |
| CAS in `allocate` | `acquire` / `acquire` | Acquires the block; a failed attempt still re-reads `node->next_index` on retry |
| Initial load in `deallocate` | `relaxed` | Value is only stored, never dereferenced |
| CAS in `deallocate` | `release` | Publishes the write to `node->next_index` |
| Diagnostic counters | `relaxed` | Not part of any synchronization relationship |

Each atomic operation uses the minimum ordering sufficient for its correctness guarantee, rather than defaulting to `seq_cst`.

## ABA Problem: Identification, Analysis, and Fix

### Reproduction

Stress testing (8 threads, an 8-block pool, 1,000,000 `allocate`/`deallocate` iterations per thread) triggered a segmentation fault inside the CAS loop of `allocate()`:

![ABA error 1](./docs/ABA_error_image1.png)

The debugger showed `node = 0x5`. This is not a valid address (valid addresses are multiples of 8) — it matches a `thread_id` written by a worker thread, proving that a block currently in use had been reinserted into the free list.

![ABA error 2](./docs/ABA_error_image2.png)
![ABA error 3](./docs/ABA_error_image3.png)

### Root Cause

CAS compares pointer values only, and cannot distinguish "the original X" from "an X that was popped and pushed back":

1. Thread A reads `head == X` and obtains `X->next == Y`, then is preempted.
2. Thread B pops X, pops Y, and pushes X back. `head` is X again — but Y is now in active use by B.
3. Thread A resumes. CAS observes `head == X` -> succeeds -> sets `head` to Y (unaware that Y was taken by B).
4. The next `allocate()` returns Y — Y is now concurrently owned by two threads.

The doubly-allocated block's first 8 bytes (the location of `next_index`) are then overwritten by user payload, leaving the free list pointing at an invalid address.

### Why This Design Is Particularly Susceptible

All blocks reside in a fixed static array, so addresses are reused at very high frequency. General-purpose heap allocators exhibit a significantly lower ABA probability because addresses are not immediately recycled — but that is incidental protection, not a correctness guarantee.

### Fix

* **Approach**: `head` was changed from `atomic<FreeNode*>` to `atomic<uint64_t>`, packing a 16-bit index and a 48-bit version counter.
* Every successful modification of `head` increments the version by 1, allowing CAS to distinguish "the original X" from "a recycled X".
* **Why an index rather than a tagged pointer**: packing the version into a pointer's unused high bits leaves only 16 bits, which wraps around within microseconds at modern CAS rates. Since all blocks live in a single static array, replacing the pointer with an array index yields a 48-bit version and removes any dependency on platform address-width assumptions. A 48-bit version requires on the order of 10^14 modifications to wrap.
* Versioning is **probabilistic** protection, not an absolute guarantee; the bit width determines how hard it is to wrap around.

### Verification

* Before the fix: the stress test segfaulted.
* After the fix: the same stress test passed completely, and all single-threaded tests remained green.
* ThreadSanitizer was subsequently applied to verify the integrity of the synchronization relationships (see Test Strategy).

## Test Strategy

### Single-Threaded Functional Tests

1. Verified that every allocated address is 8-byte aligned and unique (uniqueness checked via `std::set`), and that the number of blocks handed out equals the pool capacity.
2. Verified the free list is empty once the pool is fully allocated.
3. Verified correct behaviour after full deallocation, followed by a second full allocation cycle.
4. Verified the accuracy of `used()`, `available()`, and `peakUsage()` across multiple allocation/deallocation rounds.
5. RAII functional test: verified `makeUnique` behaviour and exception safety.

### Multi-Threaded Functional Tests

#### Methodology

Each thread acquires a block, writes its own `thread_id` into it, calls `yield()` to give up its time slice, then reads the value back. A mismatch means the same block was concurrently handed to another thread.

A `volatile` pointer is used so the compiler cannot fold the write and the read-back together and eliminate the check.

`std::thread::hardware_concurrency()` reports 12 logical cores on the test machine, but the thread count is set to 8 because the pool holds 8 blocks — more than 8 threads would simply fail to allocate, reducing rather than increasing contention. A high iteration count (1,000,000) combined with a small pool maximizes contention density; a large pool dilutes contention and masks the race.

> Note: this configuration targets **correctness** testing (the small pool is chosen deliberately to maximize contention). The **benchmark** uses `MemoryPool<65536, 32>` (2,048 blocks) so that allocation failures do not distort the measurements.

#### Stress Test Design Considerations

`conflictCount` uses `memory_order_relaxed`. Beyond the cost consideration, excessive synchronization suppresses thread interleaving and lowers the probability of triggering the very race the test is looking for. Worker threads only increment atomic counters; all assertions run on the main thread after `join()`, because console output and the pass/fail counters are not thread-safe.

#### Limitations

Concurrency bugs are probabilistic — passing a test does not mean the code is free of them. This project's stress test passed cleanly while ThreadSanitizer still reported two data races (see below).

### ThreadSanitizer Verification

**Environment**: WSL2 Ubuntu 20.04 / GCC 10

**Compilation**: `g++-10 -std=c++17 -g -O1 -fsanitize=thread -pthread test_main.cpp -o test_tsan`

**Execution**: `setarch $(uname -m) -R ./test_tsan` (ASLR must be disabled under WSL, otherwise TSan's shadow memory mapping fails)

| Stage | Stress Test | TSan |
| --- | --- | --- |
| Original version | Segfault (ABA) | — |
| After tagged-index fix | Pass | 2 data races |
| `next_index` changed to `atomic` | Pass | 1 race class (plain write from test vs atomic read from pool) |
| Test write offset shifted to byte 8 | Pass | **Zero warnings** |

**Key finding**: TSan reported races even while the stress test was fully green.

* **Issue**: writing `thread_id` at offset 0 raced against the free list's speculative read of `next_index` (the first 8 bytes).
* **Fix**: the test payload write was moved past the 8th byte.
* **Insight**: an intrusive free list makes user data and free-list metadata overlap in the same memory. This is an inherent property of the design (documented under Known Limitations).

Pre-fix log: [docs/tsan_before_fix.log](./docs/tsan_before_fix.log)

Post-fix log: [docs/tsan_after_fix.log](./docs/tsan_after_fix.log)

## Performance Benchmarks

**Environment**: Windows / MinGW GCC 14 / `-O2`

**Method**: 1,000 batches x 1,000 `allocate` + `deallocate` pairs per batch; reported values are per-batch averages

**Baseline**: `new Block32` / `delete` (`Block32` is a 32-byte struct matching the pool's block size)

### Results

#### Single-Threaded (latency, ns)

| | p50 | p99 | p99.9 | max |
| --- | --- | --- | --- | --- |
| MemoryPool | 19.7 | 26.2 | 50.8 | 52.6 |
| MutexPool | 21.9 | 28.8 | 45.7 | 58.1 |
| new/delete | 26.5 | 35.1 | 86.2 | 95.6 |

#### Multi-Threaded (throughput, M ops/sec)

| | N=1 | N=2 | N=4 | N=8 |
| --- | --- | --- | --- | --- |
| MemoryPool | 48.7 | 12.0 | 6.1 | 5.4 |
| MutexPool | 43.9 | 19.6 | 29.5 | 15.5 |
| new/delete | 36.4 | 69.0 | 130.4 | 159.2 |

### Analysis

#### Single-Threaded

* **p50 improved by roughly 26%**, with high run-to-run consistency: across three independent runs the p50 values were identical (MemoryPool 19.7 / MutexPool 21.9 / new 26.5 ns). This corresponds to a fixed-length instruction sequence with no branches that lead down different paths.
* **Tail latency**: `new`/`delete` reached 86.2 ns at p99.9, significantly higher than either pool (45.7 / 50.8 ns). A general-purpose allocator occasionally has to walk bins, coalesce blocks, or make a system call. The pool's execution path has constant length.
* **MemoryPool's max fluctuates widely (28.9 ~ 131.5 ns)**. This is attributed to OS scheduling interference — a batch preempted mid-run raises that batch's average — rather than to the allocator itself. On a general-purpose OS this cannot be eliminated; p50 and p99 are the cleaner metrics.
* **MemoryPool is only ~10% faster than MutexPool** under zero contention, because `std::mutex` takes an uncontended fast path whose cost is comparable to a single CAS. **The complexity of the lock-free design yields almost no return in this scenario.**

#### Multi-Threaded

* **Throughput collapses at N >= 2** (48.7 -> 12.0 M ops/s). A single shared `head` causes the containing cache line to bounce between cores, as every CAS must acquire exclusive ownership of that line.
* **MutexPool is comparatively more stable.** This is counter-intuitive but real: under contention a mutex puts threads to sleep, reducing sustained pressure on the cache line, whereas lock-free retry loops keep hammering it. **What lock-free guarantees is non-blocking progress — the system does not stall because one thread was preempted — not raw throughput.**
* **`new`/`delete` scales close to linearly** (36.4 -> 159.2 M ops/s). Modern `malloc` implementations use thread-local caches, so small-object allocation barely touches shared state. The trade-offs are an unpredictable memory footprint and runtime requests to the OS — precisely what the embedded constraints of this project forbid.

### Optimization Attempt: Cache Line Alignment (reverted)

* **Hypothesis**: `head` and the two diagnostic counters share a single cache line and may interfere with each other through false sharing.
* **Experiment**: applied `alignas(64)` to all three atomic members.
* **Result**: no meaningful throughput improvement (N=2: 12.4 -> 11.1 M ops/s, within measurement noise). The bottleneck was therefore identified as **true sharing** — all threads contend for the same `head` — rather than false sharing. Alignment cannot help with genuine contention on a single variable.
* **Decision: reverted.** `alignas(64)` introduces up to 56 bytes of padding per atomic member. For `MemoryPool<256, 32>` that is a 75% increase in footprint, which directly conflicts with this project's core constraint of simulating a constrained MCU SRAM. Trading 75% of the memory budget for an improvement that cannot be measured is the wrong call in a memory-constrained context.

### Conclusion and Applicability

MemoryPool's value lies in **low and highly predictable single-threaded latency**, zero dynamic allocation, and a memory footprint fixed at compile time. It is **not** designed for multi-threaded throughput — the single shared free list limits scalability. See Future Work for the intended direction.

### Notes on Measurement Methodology

* **Why batch averaging**: `steady_clock` resolution on Windows is 100 ns, while a single `allocate`+`deallocate` pair takes about 19 ns — smaller than the clock's smallest tick. Timing individual operations yields only multiples of 0 or 100 ns. Measuring the total time of a 1,000-iteration batch and dividing dilutes the resolution error to about 1%.
* **Cost of this approach**: what is measured is the distribution of *batch average* latency; an isolated spike is diluted across the other 999 operations in its batch.
* **Timer overhead**: `steady_clock::now()` costs about 25.5 ns per call — slower than the operation being measured. Batch timing calls `now()` only twice per 1,000 operations, amortizing to roughly 0.05 ns per operation, which is negligible.
* **Preventing optimization**: under `-O2` the compiler recognizes that a block allocated and immediately released with an unused result has no observable effect, and deletes the entire loop. Pointer values are accumulated into a `volatile` variable to give the loop an observable side effect.

### Basis of Comparison

These measurements assume a workload of fixed-size allocations cycled within the pool — precisely the scenario MemoryPool is designed for. `new`/`delete`, as a general-purpose allocator, must handle arbitrary sizes, heap fragmentation, and cross-thread deallocation, none of which this project supports; part of its overhead comes from those capabilities. The comparison illustrates the advantage of a domain-specific allocator in a specific scenario, not general allocator superiority.

## Design Trade-offs

**1. Returns `nullptr` on exhaustion instead of throwing `std::bad_alloc`**

* *Rationale*: embedded context. Exception support requires unwinding tables that consume ROM, and throwing has unpredictable latency, which conflicts with the goal of O(1) worst-case behaviour.
* *Cost*: callers must check the return value themselves; forgetting to check results in a null dereference.

**2. Diagnostic counters are point-in-time snapshots, not guaranteed to be current**

* *Rationale*: in a concurrent environment any value may already be stale by the time it returns. Guaranteeing consistency would require a lock, defeating the lock-free design.
* *Cost*: the counters must not be used to drive control flow. This contract is stated explicitly in the API table above.

**3. `operator new` takes a concrete type rather than a generic template**

* *Rationale*: the original signature `template<typename Pool> void* operator new(size_t, Pool&)` also matched `std::set`'s internal placement new (`::new(__node) _Rb_tree_node<...>`), producing a compile error about calling `blocksize()` on a red-black tree node pointer. Restricting the parameter to `MemoryPool<P,B>&` restores type isolation.
* *Lesson*: over-generic templates break type isolation, and a global `operator new` overload is an especially dangerous place for it.

**4. `makeUnique` relies on placement delete rather than an explicit try/catch**

* *Rationale*: when the constructor throws, the compiler automatically calls the matching placement `operator delete`, which keeps the code minimal.
* *Cost*: GCC's `-Wmismatched-new-delete` produces a false positive here, requiring local suppression. Correct reclamation was verified by an exception-safety test running 1,000 throwing constructions.

**5. Diagnostic accessors do not assert cross-variable invariants**

* *Rationale*: `used() <= peakUsage()` involves two independent atomic variables. The state can change between the two loads, so asserting the invariant inside a diagnostic accessor would abort the program spuriously.

## Known Limitations

* **Speculative read**: `allocate` may read the first 8 bytes (the `next_index` location) of a block that was just handed out. `next_index` was changed to `std::atomic` so this access is well-defined under the standard; however, if user code stores data in the first 8 bytes, that data may be read by the pool as an atomic load. The value read only causes a CAS retry and does not affect correctness. Fully eliminating this requires hazard pointers or epoch-based reclamation.
* **Multi-threaded throughput** is bottlenecked by the single shared free list and degrades at N >= 2 due to cache line contention (see Performance Benchmarks). See Future Work.
* **Object lifetime**: block memory transitions between `FreeNode` and user types via `reinterpret_cast` without explicitly constructing a `FreeNode` through placement new. Since `std::atomic<uint64_t>` has the same layout as `uint64_t` and carries no additional state, all major compilers handle this correctly in practice, but it remains a grey area with respect to the standard.
* **GCC compatibility**: `#pragma GCC diagnostic ignored "-Wmismatched-new-delete"` produces a `-Wpragmas` warning on GCC versions earlier than 11.

## Future Work

* **Per-thread free lists**: give each thread a small local free list, borrowing from the global pool only when it runs dry (the tcache approach used by modern `malloc`). This would preserve the compile-time memory bound while eliminating most contention — the correct direction for fixing multi-threaded scalability.
* **Multi-size pool dispatch** (16/32/64 bytes).
