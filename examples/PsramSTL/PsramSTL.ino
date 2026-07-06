//
// PSRAM + STL containers for the STM32F723E-Discovery board.
//
// PsramAllocator<T> wraps PsramHeap as a standard C++ Allocator, so it
// plugs directly into STL containers - e.g.
// std::vector<T, PsramAllocator<T>> - letting you write normal, idiomatic
// C++ (push_back, resize, range-for, ...) while every byte of storage
// actually lives in the external 512KB chip instead of the STM32's
// limited internal SRAM.
//
// Also demonstrates PsramHeap::reallocate() and PsramHeap::is_psram()
// directly, for code that wants to manage PSRAM without going through a
// container.
//

#include <STM32F723PSRAM.h>
#include <vector>

void setup() {
  Serial.begin(115200);
  while (!Serial) delay(10);
  Serial.println("STM32F723 Discovery - PSRAM + STL containers");

  if (!PsramHeap::begin()) {
    Serial.println("PSRAM/FMC init failed!");
    while (true) delay(1000);
  }
  Serial.print("PSRAM free: ");
  Serial.print(PsramHeap::freeBytes());
  Serial.println(" bytes");

  // A std::vector whose storage lives entirely in PSRAM
  std::vector<uint8_t, PsramAllocator<uint8_t>> buffer;
  buffer.resize(200000);
  Serial.print("Allocated a ");
  Serial.print(buffer.size());
  Serial.println("-byte vector in PSRAM");

  for (size_t i = 0; i < buffer.size(); i++) buffer[i] = (uint8_t)i;
  size_t errors = 0;
  for (size_t i = 0; i < buffer.size(); i++) {
    if (buffer[i] != (uint8_t)i) errors++;
  }
  Serial.print("Verify: ");
  Serial.println(errors == 0 ? "PASSED" : "FAILED");

  Serial.print("PSRAM free after allocation: ");
  Serial.print(PsramHeap::freeBytes());
  Serial.println(" bytes");

  // shrink it - the freed tail becomes available for the next allocation
  buffer.resize(1000);
  buffer.shrink_to_fit();
  Serial.print("PSRAM free after shrink_to_fit(): ");
  Serial.print(PsramHeap::freeBytes());
  Serial.println(" bytes");

  // a second, independent allocation reusing the space just freed above
  std::vector<uint32_t, PsramAllocator<uint32_t>> other(50000, 0xDEADBEEF);
  Serial.print("Second vector: ");
  Serial.print(other.size());
  Serial.print(" x uint32_t, first value 0x");
  Serial.println(other[0], HEX);

  // is_psram(): distinguishes a PSRAM allocation from an ordinary stack/
  // internal-SRAM address
  int stackVar = 0;
  Serial.print("is_psram(&other[0]) -> ");
  Serial.println(PsramHeap::is_psram(&other[0]) ? "true" : "false");
  Serial.print("is_psram(&stackVar) -> ");
  Serial.println(PsramHeap::is_psram(&stackVar) ? "true" : "false");

  // reallocate(): grow/shrink a raw PsramHeap allocation directly, without
  // going through a container
  void *raw = PsramHeap::allocate(100);
  memset(raw, 0x42, 100);
  Serial.print("raw block: 100 bytes at 0x");
  Serial.println((uintptr_t)raw, HEX);

  raw = PsramHeap::reallocate(raw, 5000);
  Serial.print("after reallocate(5000): first 100 bytes still 0x42? ");
  bool preserved = true;
  for (int i = 0; i < 100; i++) {
    if (((uint8_t *)raw)[i] != 0x42) preserved = false;
  }
  Serial.println(preserved ? "yes" : "no");

  raw = PsramHeap::reallocate(raw, 10);
  Serial.println("shrunk back to 10 bytes");

  raw = PsramHeap::reallocate(raw, 0);  // same as deallocate()
  Serial.print("reallocate(ptr, 0) returned: 0x");
  Serial.println((uintptr_t)raw, HEX);

  Serial.print("PSRAM free at end: ");
  Serial.print(PsramHeap::freeBytes());
  Serial.println(" bytes");
}

void loop() { delay(1000); }
