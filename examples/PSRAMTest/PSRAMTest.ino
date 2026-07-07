//
// PSRAM heap test for the STM32F723E-Discovery board.
//
// Allocates almost the entire 512KB chip as one block via PSRAMHeap,
// fills it with a test pattern and reads it back to verify. Because PSRAM
// is left cacheable (see stm-disco-psram.h for why), the D-Cache is
// explicitly cleaned + invalidated for the tested range between the write
// and read passes - otherwise the read could "pass" by just hitting the
// CPU's own cached copy without ever really talking to the external chip.
//

#include <stm-disco-psram.h>

void setup() {
  Serial.begin(115200);
  while (!Serial) delay(10);
  Serial.println("STM32F723 Discovery - PSRAM heap test");

  if (!PSRAMHeap::begin()) {
    Serial.println("PSRAM/FMC init failed!");
    while (true) delay(1000);
  }
  Serial.print("PSRAM capacity: ");
  Serial.print(PSRAMHeap::capacityBytes());
  Serial.println(" bytes");

  size_t testSize = PSRAMHeap::freeBytes();
  uint16_t *buf = (uint16_t *)PSRAMHeap::allocate(testSize);
  if (buf == nullptr) {
    Serial.println("allocate() failed!");
    while (true) delay(1000);
  }
  size_t words = testSize / 2;

  Serial.print("Writing test pattern to ");
  Serial.print(testSize / 1024);
  Serial.println(" KB...");
  uint32_t startMs = millis();
  for (size_t i = 0; i < words; i++) buf[i] = (uint16_t)(i ^ 0xA5A5);
  SCB_CleanDCache_by_Addr((uint32_t *)buf, testSize);
  SCB_InvalidateDCache_by_Addr((uint32_t *)buf, testSize);
  uint32_t writeMs = millis() - startMs;

  Serial.println("Reading back and verifying...");
  startMs = millis();
  size_t errors = 0;
  for (size_t i = 0; i < words; i++) {
    if (buf[i] != (uint16_t)(i ^ 0xA5A5)) errors++;
  }
  uint32_t readMs = millis() - startMs;

  Serial.print("Write: ");
  Serial.print(writeMs);
  Serial.println(" ms");
  Serial.print("Read+verify: ");
  Serial.print(readMs);
  Serial.println(" ms");
  Serial.println(errors == 0 ? "PSRAM test PASSED" : "PSRAM test FAILED");

  PSRAMHeap::deallocate(buf);
  Serial.print("PSRAM free after deallocate(): ");
  Serial.print(PSRAMHeap::freeBytes());
  Serial.println(" bytes");
}

void loop() { delay(1000); }
