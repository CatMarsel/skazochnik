#pragma once
#include <Arduino.h>
constexpr uint32_t MAX_STORY=192UL*1024*1024;
uint32_t skCRC(uint32_t previous,const uint8_t* data,size_t n);
bool cardInit();
bool inspectStory(const char* path,bool fullCRC,uint32_t* storedCRC=nullptr);
bool playStory(const char* path);
void stopStory(bool clear=true);
void tickStory();
bool isPlaying();
uint32_t playSeconds();
extern const char* lastError;
