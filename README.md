# stm32f723-psram

[![Arduino Library](https://img.shields.io/badge/Arduino-library-00979D.svg?logo=arduino)](https://www.arduino.cc/)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

External PSRAM support for the **STM32F723E-Discovery** board.

The board has a 512KB external PSRAM chip (IS61WV51216BLL-10MLI), wired on the FMC parallel
bus - Bank1/NE1 at `0x60000000` - sharing the same data/address bus as the on-board LCD (which
sits on Bank2/NE2 at `0x64000000` instead). This library brings that chip up and provides a
small heap allocator on top of it, plus a C++ `Allocator` so it can be used with STL containers.

## Why a separate allocator instead of just `malloc()`/`free()`?

The toolchain's real `malloc()`/`free()` grow the heap via `_sbrk()` (see
`SrcWrapper/src/syscalls.c` in the STM32 Arduino core), which just linearly extends **one**
pointer from the end of internal SRAM towards the stack. It has no notion of jumping to a
second, disjoint memory bank like this board's PSRAM at `0x60000000` - overriding it to "spill
into" PSRAM once internal RAM is full is the kind of thing that looks like it works and then
breaks in some corner case, since the allocator assumes a single contiguous region.

Instead, `PsramHeap` below manages the PSRAM chip as its own, separate pool - the same pattern
ESP32's Arduino core uses for its external PSRAM via `ps_malloc()` (a distinct call from the
regular `malloc()`, not a redirected one).

## Why PSRAM doesn't need the MPU fix the LCD needs

If you've looked at the `screen` example in `arduino-audio-tools`'s
`examples/examples-custom-boards/stm32f723-discovery/`, you'll know the on-board LCD needs an
MPU region marking its FMC window non-cacheable, or writes get silently absorbed by the
Cortex-M7's D-Cache instead of reaching the panel. PSRAM is the opposite case: it's plain bulk
memory, not a command/status register interface, so you *want* it cacheable for speed - it just
uses the Cortex-M7's default cacheable "Normal RAM" attributes, and this library doesn't touch
the MPU at all.

## API

```cpp
#include <STM32F723PSRAM.h>

PsramHeap::begin();                 // brings up the FMC bus + allocator, returns bool
PsramHeap::capacityBytes();         // 512 * 1024
PsramHeap::freeBytes();             // bytes currently free

void *p = PsramHeap::allocate(1000);
p = PsramHeap::reallocate(p, 5000); // grow/shrink, like realloc()
PsramHeap::deallocate(p);           // same as reallocate(p, 0)

PsramHeap::is_psram(p);             // true if p points into the PSRAM window
```

`reallocate()` follows the standard `realloc()` contract: `ptr == nullptr` behaves like
`allocate()`, `size == 0` behaves like `deallocate()`, and a failed grow leaves the original
block untouched and returns `nullptr`.

### With STL containers

```cpp
#include <STM32F723PSRAM.h>
#include <vector>

PsramHeap::begin();

std::vector<uint8_t, PsramAllocator<uint8_t>> buffer;
buffer.resize(200000);   // storage lives in PSRAM, not internal SRAM
buffer[0] = 42;
```

`PsramAllocator<T>` is a minimal C++ `Allocator` (just `value_type`, `allocate`, `deallocate`)
wrapping `PsramHeap` - that's the whole interface the STL needs, so it drops straight into
`std::vector`, `std::basic_string`, or any other container that accepts a custom allocator.

## Notes / limitations

- `PsramHeap` is a first-fit, address-ordered free-list allocator. `deallocate()` coalesces a
  freed block with the *next* block by address if that one is also free, but not with the
  *previous* one (would need a doubly-linked list) - fine for typical use, but a long-lived
  application that frees and reallocates a lot may see more fragmentation than a general-purpose
  allocator would.
- Not thread-safe / not ISR-safe - don't call into `PsramHeap` from an interrupt handler while
  the main thread might also be allocating.
- If you ever DMA into or out of a PSRAM-backed buffer, remember it's cacheable: clean the cache
  before a DMA read of CPU-written data, and invalidate it before the CPU reads DMA-written data
  (see `SCB_CleanDCache_by_Addr()`/`SCB_InvalidateDCache_by_Addr()`, as used in the `PsramTest`
  example).

## Examples

- `PsramTest` - low-level heap test: allocates almost the whole chip as one block, fills it with
  a pattern and verifies it, with explicit cache maintenance so the test can't accidentally pass
  by just reading back the CPU's own cached copy.
- `PsramSTL` - `std::vector` backed by PSRAM via `PsramAllocator<T>`, plus direct use of
  `PsramHeap::reallocate()` and `PsramHeap::is_psram()`.
