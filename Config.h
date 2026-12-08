#pragma once
// Classic ESP32; all numbers denote GPIOs marked Dxx, not the physical header positions.
// All FOUR TFT chip selects are physically connected to this ONE output.
constexpr int TFT_CS=33, TFT_SCK=18, TFT_MOSI=23, TFT_DC=16, TFT_RST=22;

// Leave the profile matching your actual SD wires. The card ALWAYS needs a separate CS.
// 1 = EasyEDA SD, 0 = earlier Full_SD, 2 = SD shares the TFT clock and data output.
#define SD_PROFILE 1
#if SD_PROFILE == 1
constexpr int CARD_CS=4, CARD_SCK=15, CARD_MOSI=5, CARD_MISO=2;
#elif SD_PROFILE == 0
constexpr int CARD_CS=32, CARD_SCK=14, CARD_MOSI=13, CARD_MISO=34;
#elif SD_PROFILE == 2
constexpr int CARD_CS=13, CARD_SCK=TFT_SCK, CARD_MOSI=TFT_MOSI, CARD_MISO=19;
#else
#error "Choose SD_PROFILE 0, 1 or 2"
#endif
constexpr int AMP_BCLK=21, AMP_WS=19, AMP_DIN=3; // MAX98357A DIN is the ESP32 data OUTPUT
constexpr unsigned TFT_HZ=27000000, CARD_HZ=10000000;
constexpr char AP_NAME[]="SKAZOCHNIK", AP_PASS[]="skazka2026";
// One transform for EVERY screen: 0 normal, 1 horizontal reflection, 2 rotate 180, 3 both.
constexpr unsigned DISPLAY_TRANSFORM=0;
static_assert(DISPLAY_TRANSFORM<4 && CARD_CS!=TFT_CS, "Invalid TFT transform or SD CS collision");
