# stm-disco-psram

[![Arduino Library](https://img.shields.io/badge/Arduino-library-00979D.svg?logo=arduino)](https://www.arduino.cc/)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

External PSRAM support for ST Discovery kits wired with an async PSRAM chip on the FMC parallel bus. Currently supported:

- **STM32F723E-Discovery**

This board has a 512KB external PSRAM chip (IS61WV51216BLL-10MLI), wired on the FMC parallel bus -
Bank1/NE1 at `0x60000000` - sharing the same data/address bus as the on-board LCD (which sits on
Bank2/NE2 at `0x64000000` instead). This library brings that chip up and provides a small heap
allocator on top of it, plus a C++ `Allocator` so it can be used with STL containers.

### Board detection

When the board could be detected, the base address and capacity is defined automatically. I you have a custom board you can set the values yourself:

```cpp
// unrecognized board: set base/size explicitly instead
PSRAMHeap::setBaseAddress(0x60000000UL);
PSRAMHeap::setCapacityBytes(512UL * 1024UL);
PSRAMHeap::begin();  // returns false if base/size are still 0
```

**Not supported:** SDRAM boards (F429I/F469I/F746G/F769I/H747I-Discovery) and OctoSPI/HexaSPI
PSRAM boards (L4P5G-DK, H7S7L8-DK, STM32L4R9-Discovery) use a different peripheral/bus, not just
different pins - out of scope for this library.

## Why a separate allocator instead of just `malloc()`/`free()`?

The toolchain's real `malloc()`/`free()` grow the heap via `_sbrk()` (see
`SrcWrapper/src/syscalls.c` in the STM32 Arduino core), which just linearly extends **one**
pointer from the end of internal SRAM towards the stack. It has no notion of jumping to a
second, disjoint memory bank like this board's PSRAM at `0x60000000` - overriding it to "spill
into" PSRAM once internal RAM is full is the kind of thing that looks like it works and then
breaks in some corner case, since the allocator assumes a single contiguous region.

Instead, `PSRAMHeap` below manages the PSRAM chip as its own, separate pool with its own
`allocate()`/`deallocate()` calls, distinct from the regular `malloc()`/`free()`.


## API

```cpp
#include <stm-disco-psram.h>

PSRAMHeap::begin();                 // brings up the FMC bus + allocator, returns bool
PSRAMHeap::capacityBytes();         // 512 * 1024
PSRAMHeap::freeBytes();             // bytes currently free

void *p = PSRAMHeap::allocate(1000);
p = PSRAMHeap::reallocate(p, 5000); // grow/shrink, like realloc()
PSRAMHeap::deallocate(p);           // same as reallocate(p, 0)

PSRAMHeap::is_psram(p);             // true if p points into the PSRAM window
```

`reallocate()` follows the standard `realloc()` contract: `ptr == nullptr` behaves like
`allocate()`, `size == 0` behaves like `deallocate()`, and a failed grow leaves the original
block untouched and returns `nullptr`.

`deallocate()` also accepts pointers that didn't come from `PSRAMHeap` at all: anything outside
the PSRAM window is forwarded to the standard `free()` instead, so it can be used as a single
"free either kind of pointer" call without the caller tracking which heap a given pointer came
from.

### With STL containers

```cpp
#include <stm-disco-psram.h>
#include <vector>

PSRAMHeap::begin();

std::vector<uint8_t, PSRAMAllocator<uint8_t>> buffer;
buffer.resize(200000);   // storage lives in PSRAM, not internal SRAM
buffer[0] = 42;
```

`PSRAMAllocator<T>` is a minimal C++ `Allocator` (just `value_type`, `allocate`, `deallocate`)
wrapping `PSRAMHeap` - that's the whole interface the STL needs, so it drops straight into
`std::vector`, `std::basic_string`, or any other container that accepts a custom allocator.

### ESP32-compatible API

For code that's shared with ESP32 (where `ps_malloc()`/`ps_calloc()`/`ps_realloc()` are the
standard way to allocate from PSRAM), the same names are available here as global, C-callable
functions:

```cpp
#include <stm-disco-psram.h>

PSRAMHeap::begin();

void *p = ps_malloc(1000);
p = ps_calloc(10, 100);     // zero-initialized
p = ps_realloc(p, 5000);
ps_free(p);
```

These are thin wrappers over `PSRAMHeap::allocate()`/`reallocate()`/`deallocate()`. Note the one
difference from ESP32: freeing uses `ps_free()`, not plain `free()`. On ESP32, the IDF heap
allocator is unified across internal and external RAM, so plain `free()` already knows about
PSRAM pointers. Here, PSRAM is a separate pool from the toolchain's real heap (see above), so
`free()` itself is left alone - `ps_free()` is the PSRAM-aware equivalent, and (like
`PSRAMHeap::deallocate()`, which it calls) it's still safe to hand it a pointer from either heap.

## Notes / limitations

- `PSRAMHeap` is a first-fit, address-ordered free-list allocator. `deallocate()` coalesces a
  freed block with the *next* block by address if that one is also free, but not with the
  *previous* one (would need a doubly-linked list) - fine for typical use, but a long-lived
  application that frees and reallocates a lot may see more fragmentation than a general-purpose
  allocator would.
- Not thread-safe / not ISR-safe - don't call into `PSRAMHeap` from an interrupt handler while
  the main thread might also be allocating.
- If you ever DMA into or out of a PSRAM-backed buffer, remember it's cacheable: clean the cache
  before a DMA read of CPU-written data, and invalidate it before the CPU reads DMA-written data
  (see `SCB_CleanDCache_by_Addr()`/`SCB_InvalidateDCache_by_Addr()`, as used in the `PSRAMTest`
  example).

## Examples

- `PSRAMTest` - low-level heap test: allocates almost the whole chip as one block, fills it with
  a pattern and verifies it, with explicit cache maintenance so the test can't accidentally pass
  by just reading back the CPU's own cached copy.
- `PSRAM-STL` - `std::vector` backed by PSRAM via `PSRAMAllocator<T>`, plus direct use of
  `PSRAMHeap::reallocate()` and `PSRAMHeap::is_psram()`.
