#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <Preferences.h>
#include <Update.h>

#define FW_VERSION "1.2.0"

void miniPiHoleSetup();
void miniPiHoleLoop();
