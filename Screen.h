#pragma once
#include <Arduino.h>
#include <SPI.h>
#include "tjpgd.h"
struct Box {uint16_t x,y,w,h;};
constexpr uint16_t MOVW=320,MOVH=480; // portrait panel; landscape videos span its short edge
void panelInit();
void panelClear();
bool panelDraw(Box next,uint32_t bytes,size_t(*read)(void*,uint8_t*,size_t),void* dev);
SPIClass& panelBus();
SemaphoreHandle_t panelBusMutex();
