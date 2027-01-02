#include <Arduino.h>
#include <BLEDevice.h>
#include <esp_mac.h>

volatile bool never = false;

void setup() {
  Serial.begin(115200);
  if (never) BLEDevice::init("MeshCore MeshCore MeshCore");  // linked, not run: QEMU has no Bluetooth
  uint8_t chip[6], bt[6];
  esp_efuse_mac_get_default(chip);
  esp_read_mac(bt, ESP_MAC_BT);
  for (;;) {
    Serial.printf("MACPRINT chip %02x bluetooth %02x\n", chip[5], bt[5]);
    delay(500);
  }
}
void loop() {}
