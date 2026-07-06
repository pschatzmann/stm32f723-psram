#pragma once

#if defined(ARDUINO_ARCH_STM32) || defined(STM32)

#include <Arduino.h>
#include <cstring>

extern "C" {
#include "stm32f7xx_hal.h"
}

/**
 * @brief First-fit, address-ordered free-list allocator for the 512KB
 * external PSRAM chip (IS61WV51216BLL-10MLI) on the STM32F723E-Discovery
 * board, wired on FMC Bank1 (NE1) at 0x60000000, sharing the same
 * data/address bus as the on-board LCD (which sits on NE2/Bank2 instead -
 * see the STM32CubeF7 BSP's stm32f723e_discovery_psram.c, which this
 * bring-up is ported from).
 *
 * PsramHeap::begin() brings up the FMC bus itself, so it's the only call
 * needed before using allocate()/deallocate()/reallocate() - or
 * PsramAllocator<T> below with any STL container.
 *
 * Kept completely separate from the toolchain's real malloc()/free():
 * those grow the heap via _sbrk() (see SrcWrapper/src/syscalls.c in the
 * STM32 Arduino core), which just linearly extends one pointer from the
 * end of internal SRAM towards the stack - it has no notion of jumping to
 * a disjoint external bank like this board's PSRAM, so overriding it to
 * "spill into" PSRAM once internal RAM is full would be fragile. This is
 * the same pattern ESP32's Arduino core uses for its external PSRAM via
 * ps_malloc() - a separate pool, not a redirected malloc().
 *
 * PSRAM is plain bulk memory (unlike the LCD's command/status register
 * interface), so it's left with the Cortex-M7's default cacheable "Normal
 * RAM" attributes - no MPU changes needed here.
 *
 * @author Phil Schatzmann
 * @copyright GPLv3
 */
class PsramHeap {
  static constexpr uint32_t PSRAM_BASE = 0x60000000UL;
  static constexpr uint32_t PSRAM_SIZE_BYTES = 512UL * 1024UL;

  struct Block {
    size_t size;  // usable bytes after this header, excludes the header
    bool free;
    Block *next;  // next block by address, or nullptr at end of chip
  };
  inline static Block *head = nullptr;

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
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 |
               GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 |
               GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOD, &gpio);

    // NBL0/NBL1 (byte lane enables), D4-D12
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_7 | GPIO_PIN_8 |
               GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 |
               GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOE, &gpio);

    // A0-A5, A6-A9
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
               GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 |
               GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOF, &gpio);

    // A10-A15
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
               GPIO_PIN_4 | GPIO_PIN_5;
    HAL_GPIO_Init(GPIOG, &gpio);
  }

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
  static void splitIfWorthwhile(Block *b, size_t size) {
    if (b->size < size + sizeof(Block) + 4) return;
    Block *rem = (Block *)((uint8_t *)(b + 1) + size);
    rem->size = b->size - size - sizeof(Block);
    rem->free = true;
    rem->next = b->next;
    b->next = rem;
    b->size = size;
  }

 public:
  /// Brings up the FMC bus and initializes the allocator. Returns false if
  /// the FMC/SRAM controller failed to initialize.
  static bool begin() {
    if (!fmcBank1Init()) return false;
    head = (Block *)PSRAM_BASE;
    head->size = PSRAM_SIZE_BYTES - sizeof(Block);
    head->free = true;
    head->next = nullptr;
    return true;
  }

  /// Total chip capacity in bytes (512KB).
  static size_t capacityBytes() { return PSRAM_SIZE_BYTES; }

  static void *allocate(size_t size) {
    size = (size + 3) & ~size_t(3);  // 4-byte align
    for (Block *b = head; b != nullptr; b = b->next) {
      if (!b->free || b->size < size) continue;
      splitIfWorthwhile(b, size);
      b->free = false;
      return (void *)(b + 1);
    }
    return nullptr;
  }

  static void deallocate(void *ptr) {
    if (!ptr) return;
    Block *b = (Block *)ptr - 1;
    b->free = true;
    // coalesce with the next block by address if it's also free (no
    // coalescing with the previous block - would need a doubly-linked
    // list; fine here, a long-lived app should add it)
    if (b->next != nullptr && b->next->free) {
      b->size += sizeof(Block) + b->next->size;
      b->next = b->next->next;
    }
  }

  static size_t freeBytes() {
    size_t total = 0;
    for (Block *b = head; b != nullptr; b = b->next) {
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
  static void *reallocate(void *ptr, size_t size) {
    if (ptr == nullptr) return allocate(size);
    if (size == 0) {
      deallocate(ptr);
      return nullptr;
    }

    size = (size + 3) & ~size_t(3);
    Block *b = (Block *)ptr - 1;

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

    void *newPtr = allocate(size);
    if (newPtr == nullptr) return nullptr;  // original left intact, as per realloc()
    memcpy(newPtr, ptr, b->size < size ? b->size : size);
    deallocate(ptr);
    return newPtr;
  }

  /// True if `address` falls inside the PSRAM chip's address window.
  static bool is_psram(void *address) {
    uintptr_t a = (uintptr_t)address;
    return a >= PSRAM_BASE && a < (PSRAM_BASE + PSRAM_SIZE_BYTES);
  }
};

/// Minimal C++ Allocator over PsramHeap - usable with any STL container,
/// e.g. std::vector<uint8_t, PsramAllocator<uint8_t>>. Requires
/// PsramHeap::begin() to have been called first.
template <typename T>
struct PsramAllocator {
  using value_type = T;

  PsramAllocator() noexcept = default;
  template <typename U>
  PsramAllocator(const PsramAllocator<U> &) noexcept {}

  T *allocate(std::size_t n) {
    T *p = (T *)PsramHeap::allocate(n * sizeof(T));
    if (p == nullptr) {
      Serial.println("PsramAllocator: out of PSRAM!");
      while (true) delay(1000);
    }
    return p;
  }

  void deallocate(T *p, std::size_t) noexcept { PsramHeap::deallocate(p); }
};

template <typename T, typename U>
bool operator==(const PsramAllocator<T> &, const PsramAllocator<U> &) {
  return true;
}
template <typename T, typename U>
bool operator!=(const PsramAllocator<T> &, const PsramAllocator<U> &) {
  return false;
}

#endif  // ARDUINO_ARCH_STM32
