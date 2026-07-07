#pragma once

#if defined(ARDUINO_ARCH_STM32) || defined(STM32)

#include <Arduino.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>

extern "C" {
#include "stm32f7xx_hal.h"
}

#if defined(ARDUINO_DISCO_F723IE)
#define PSRAM_BASE_ADDRESS 0x60000000UL
#define PSRAM_SIZE_BYTES (512UL * 1024UL)
#else
#define PSRAM_BASE_ADDRESS 0
#define PSRAM_SIZE_BYTES 0
#endif

/**
 * @brief First-fit, address-ordered free-list allocator for the external
 * PSRAM chip on the STM32F723E-Discovery kit, which wires an async
 * PSRAM/pseudo-SRAM chip onto FMC Bank1 (NE1), sharing the data/address bus
 * with the on-board LCD (which sits on NE2/Bank2 instead).
 *
 * Known board profile (see stm32f723e_discovery_psram.c in the STM32CubeF7
 * BSP, which this bring-up is ported from):
 *   - STM32F723E-Discovery: IS61WV51216BLL-10MLI, 512KB usable at 0x60000000
 * Any other board needs setBaseAddress()/setCapacityBytes() called before
 * begin().
 *
 * begin() brings up the FMC bus itself, so it's the only call needed before
 * allocate()/deallocate()/reallocate() - or PSRAMAllocator<T> below with any
 * STL container.
 *
 * allocate() only ever draws from this separate pool, never from the
 * toolchain's real malloc()/free(): those grow the heap via _sbrk() (see
 * SrcWrapper/src/syscalls.c in the STM32 Arduino core), which just linearly
 * extends one pointer from the end of internal SRAM towards the stack - it
 * has no notion of jumping to a disjoint external bank like this board's
 * PSRAM, so overriding it to "spill into" PSRAM once internal RAM is full
 * would be fragile - this pool is kept separate instead. deallocate() is
 * the one exception: it forwards to the real free() for any pointer outside
 * the PSRAM window, so it can be handed pointers of either origin without
 * the caller needing to track which.
 *
 * PSRAM is plain bulk memory (unlike the LCD's command/status register
 * interface), so it's left with the Cortex-M7's default cacheable "Normal
 * RAM" attributes - no MPU changes needed here.
 *
 * @author Phil Schatzmann
 * @copyright GPLv3
 */
class PSRAMHeap {
  inline static uint32_t psram_base = PSRAM_BASE_ADDRESS;
  inline static size_t psram_size_bytes = PSRAM_SIZE_BYTES;

  struct Block {
    size_t size;  // usable bytes after this header, excludes the header
    bool free;
    Block* next;  // next block by address, or nullptr at end of chip
  };
  inline static Block* head = nullptr;

  /// Configures the GPIO pins (address/data/control lines) shared by the
  /// FMC bus in alternate-function mode.
  static void fmcGpioInit() {
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF12_FMC;

    // D0-D3, D13-D15, NOE, NWE, NE1 (chip select), A16/A17
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7 |
               GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 |
               GPIO_PIN_12 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOD, &gpio);

    // NBL0/NBL1 (byte lane enables), D4-D12
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 |
               GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13 |
               GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOE, &gpio);

    // A0-A5, A6-A9
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 |
               GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 |
               GPIO_PIN_15;
    HAL_GPIO_Init(GPIOF, &gpio);

    // A10-A15
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 |
               GPIO_PIN_5;
    HAL_GPIO_Init(GPIOG, &gpio);
  }

  /// Enables the FMC clock, wires up the GPIOs and configures FMC Bank1/NE1
  /// for the async SRAM-like PSRAM chip. Returns false on HAL init failure.
  static bool fmcBank1Init() {
    __HAL_RCC_FMC_CLK_ENABLE();
    __HAL_RCC_FMC_FORCE_RESET();
    __HAL_RCC_FMC_RELEASE_RESET();

    fmcGpioInit();

    static SRAM_HandleTypeDef hsram;
    FMC_NORSRAM_TimingTypeDef timing = {0};

    hsram.Instance = FMC_NORSRAM_DEVICE;
    hsram.Extended = FMC_NORSRAM_EXTENDED_DEVICE;
    hsram.Init.NSBank = FMC_NORSRAM_BANK1;
    hsram.Init.DataAddressMux = FMC_DATA_ADDRESS_MUX_DISABLE;
    hsram.Init.MemoryType = FMC_MEMORY_TYPE_SRAM;
    hsram.Init.MemoryDataWidth = FMC_NORSRAM_MEM_BUS_WIDTH_16;
    hsram.Init.BurstAccessMode = FMC_BURST_ACCESS_MODE_DISABLE;
    hsram.Init.WaitSignalPolarity = FMC_WAIT_SIGNAL_POLARITY_LOW;
    hsram.Init.WaitSignalActive = FMC_WAIT_TIMING_BEFORE_WS;
    hsram.Init.WriteOperation = FMC_WRITE_OPERATION_ENABLE;
    hsram.Init.WaitSignal = FMC_WAIT_SIGNAL_DISABLE;
    hsram.Init.ExtendedMode = FMC_EXTENDED_MODE_DISABLE;
    hsram.Init.AsynchronousWait = FMC_ASYNCHRONOUS_WAIT_DISABLE;
    hsram.Init.WriteBurst = FMC_WRITE_BURST_DISABLE;
    hsram.Init.WriteFifo = FMC_WRITE_FIFO_DISABLE;
    hsram.Init.PageSize = FMC_PAGE_SIZE_NONE;
    hsram.Init.ContinuousClock = FMC_CONTINUOUS_CLOCK_SYNC_ONLY;

    // Timing derived for ~108MHz FMC clock, same as the ST BSP reference
    timing.AddressSetupTime = 9;
    timing.AddressHoldTime = 2;
    timing.DataSetupTime = 6;
    timing.BusTurnAroundDuration = 1;
    timing.CLKDivision = 2;
    timing.DataLatency = 2;
    timing.AccessMode = FMC_ACCESS_MODE_A;

    return HAL_SRAM_Init(&hsram, &timing, &timing) == HAL_OK;
  }

  // splits off the tail of `b` as a new free block once it has already
  // been grown/verified to hold at least `size` usable bytes
  static void splitIfWorthwhile(Block* b, size_t size) {
    if (b->size < size + sizeof(Block) + 4) return;
    Block* rem = (Block*)((uint8_t*)(b + 1) + size);
    rem->size = b->size - size - sizeof(Block);
    rem->free = true;
    rem->next = b->next;
    b->next = rem;
    b->size = size;
  }

 public:
  /// Brings up the FMC bus and initializes the allocator. Returns false if
  /// the base address/size haven't been set (no known board profile and
  /// setBaseAddress()/setCapacityBytes() weren't called), or if the FMC/SRAM
  /// controller failed to initialize.
  static bool begin() {
    if (psram_base == 0 || psram_size_bytes == 0) return false;
    if (!fmcBank1Init()) return false;
    head = (Block*)psram_base;
    head->size = psram_size_bytes - sizeof(Block);
    head->free = true;
    head->next = nullptr;
    return true;
  }

  /// Base address of the PSRAM window (0 if not yet set - see
  /// setBaseAddress()).
  static uint32_t baseAddress() { return psram_base; }

#if PSRAM_BASE_ADDRESS == 0
  /// Overrides the PSRAM base address. Only needed on boards without a known
  /// profile; call before begin(). Has no effect once begin() has run.
  static void setBaseAddress(uint32_t base) { psram_base = base; }
#endif

  /// Total chip capacity in bytes (0 if not yet set - see setCapacityBytes()).
  static size_t capacityBytes() { return psram_size_bytes; }

#if PSRAM_SIZE_BYTES == 0
  /// Overrides the PSRAM chip size. Only needed on boards without a known
  /// profile; call before begin(). Has no effect once begin() has run.
  static void setCapacityBytes(size_t bytes) { psram_size_bytes = bytes; }
#endif

  /// Allocates `size` bytes from PSRAM (first-fit over the free list,
  /// 4-byte aligned). Returns nullptr if no free block is large enough, or
  /// if begin() hasn't been called yet.
  static void* allocate(size_t size) {
    size = (size + 3) & ~size_t(3);  // 4-byte align
    for (Block* b = head; b != nullptr; b = b->next) {
      if (!b->free || b->size < size) continue;
      splitIfWorthwhile(b, size);
      b->free = false;
      return (void*)(b + 1);
    }
    return nullptr;
  }

  /// Frees a pointer previously returned by allocate()/reallocate(). A
  /// no-op for nullptr. Pointers outside the PSRAM window are forwarded to
  /// the standard free() instead, so this can be handed pointers of either
  /// origin without the caller needing to track which.
  static void deallocate(void* ptr) {
    if (!ptr) return;
    if (!is_psram(ptr)) {
      free(ptr);  // not in PSRAM, let the standard heap handle it
      return;
    }
    Block* b = (Block*)ptr - 1;
    b->free = true;
    // coalesce with the next block by address if it's also free (no
    // coalescing with the previous block - would need a doubly-linked
    // list; fine here, a long-lived app should add it)
    if (b->next != nullptr && b->next->free) {
      b->size += sizeof(Block) + b->next->size;
      b->next = b->next->next;
    }
  }

  /// Total bytes currently free across all blocks (not necessarily one
  /// contiguous run, so a large allocate() can still fail even if this
  /// reports enough free space).
  static size_t freeBytes() {
    size_t total = 0;
    for (Block* b = head; b != nullptr; b = b->next) {
      if (b->free) total += b->size;
    }
    return total;
  }

  /// realloc()-style resize: grows/shrinks in place when possible (shrink
  /// always; grow only if the immediately following block is free and big
  /// enough), otherwise allocates elsewhere and copies - same contract as
  /// the standard realloc(): ptr==nullptr behaves like allocate(), size==0
  /// behaves like deallocate(), and a failed grow leaves the original
  /// block untouched and returns nullptr.
  static void* reallocate(void* ptr, size_t size) {
    if (ptr == nullptr) return allocate(size);
    if (size == 0) {
      deallocate(ptr);
      return nullptr;
    }

    size = (size + 3) & ~size_t(3);
    Block* b = (Block*)ptr - 1;

    if (b->size >= size) {
      splitIfWorthwhile(b, size);
      return ptr;
    }

    if (b->next != nullptr && b->next->free &&
        b->size + sizeof(Block) + b->next->size >= size) {
      b->size += sizeof(Block) + b->next->size;
      b->next = b->next->next;
      splitIfWorthwhile(b, size);
      return ptr;
    }

    void* newPtr = allocate(size);
    if (newPtr == nullptr)
      return nullptr;  // original left intact, as per realloc()
    memcpy(newPtr, ptr, b->size < size ? b->size : size);
    deallocate(ptr);
    return newPtr;
  }

  /// True if `address` falls inside the PSRAM chip's address window.
  static bool is_psram(void* address) {
    uintptr_t a = (uintptr_t)address;
    return a >= psram_base && a < (psram_base + psram_size_bytes);
  }
};

/// ESP32-style convenience wrappers over PSRAMHeap, for code that targets
/// both ESP32 (ps_malloc()/ps_calloc()/ps_realloc()/free()) and this board.
/// Unlike ESP32 - where the IDF heap allocator is unified across internal
/// and external RAM, so plain free() already knows about PSRAM pointers -
/// PSRAM here is a separate pool from the toolchain's real heap, so freeing
/// uses ps_free() instead of free(); PSRAMHeap::deallocate() (used by
/// ps_free()) still forwards non-PSRAM pointers to the real free() so it's
/// safe to call on either kind of pointer. Requires PSRAMHeap::begin() to
/// have been called first.

extern "C" {

/// Allocates `size` bytes from PSRAM. Returns nullptr on failure.
inline void* ps_malloc(size_t size) { return PSRAMHeap::allocate(size); }

/// Allocates zero-initialized memory for `n` elements of `size` bytes each
/// from PSRAM. Returns nullptr on failure or on `n * size` overflow.
inline void* ps_calloc(size_t n, size_t size) {
  if (n != 0 && size > SIZE_MAX / n) return nullptr;  // overflow guard
  size_t total = n * size;
  void* p = PSRAMHeap::allocate(total);
  if (p != nullptr) memset(p, 0, total);
  return p;
}

/// Resizes a PSRAM allocation, same contract as PSRAMHeap::reallocate().
inline void* ps_realloc(void* ptr, size_t size) {
  return PSRAMHeap::reallocate(ptr, size);
}

/// Frees memory allocated by ps_malloc()/ps_calloc()/ps_realloc() (or any
/// pointer accepted by PSRAMHeap::deallocate()).
inline void ps_free(void* ptr) { PSRAMHeap::deallocate(ptr); }

}  // extern "C"

/// Minimal C++ Allocator over PSRAMHeap - usable with any STL container,
/// e.g. std::vector<uint8_t, PSRAMAllocator<uint8_t>>. Requires
/// PSRAMHeap::begin() to have been called first.
template <typename T>
struct PSRAMAllocator {
  using value_type = T;

  PSRAMAllocator() noexcept = default;
  template <typename U>
  PSRAMAllocator(const PSRAMAllocator<U>&) noexcept {}

  /// Allocates storage for `n` objects of type T from PSRAMHeap. Halts
  /// (prints and spins) instead of returning on out-of-memory, since the
  /// STL's Allocator contract expects allocate() to either succeed or throw
  /// - and this library is built with exceptions disabled.
  T* allocate(std::size_t n) {
    T* p = (T*)PSRAMHeap::allocate(n * sizeof(T));
    if (p == nullptr) {
      Serial.println("PSRAMAllocator: out of PSRAM!");
      while (true) delay(1000);
    }
    return p;
  }

  /// Returns storage previously obtained from allocate() back to PSRAMHeap.
  void deallocate(T* p, std::size_t) noexcept { PSRAMHeap::deallocate(p); }
};

/// PSRAMAllocator is stateless (every instance shares the same PSRAMHeap),
/// so any two instances - regardless of T/U - are interchangeable.
template <typename T, typename U>
bool operator==(const PSRAMAllocator<T>&, const PSRAMAllocator<U>&) {
  return true;
}
template <typename T, typename U>
bool operator!=(const PSRAMAllocator<T>&, const PSRAMAllocator<U>&) {
  return false;
}




#endif  // ARDUINO_ARCH_STM32
