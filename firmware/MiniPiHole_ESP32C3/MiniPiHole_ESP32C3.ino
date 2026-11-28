/*
  ESP32-C3 SuperMini - Mini Pi-hole (DNS Ad Blocker + USB OTG & Web OTA)
  ----------------------------------------------------------------------
  Arduino IDE settings:
    Board: "ESP32C3 Dev Module"
    USB CDC On Boot: "Enabled"
    Flash size: 4MB
    Partition Scheme: "Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS)"
*/

#include "MiniPiHole.h"

void setup() {
  miniPiHoleSetup();
}

void loop() {
  miniPiHoleLoop();
}
