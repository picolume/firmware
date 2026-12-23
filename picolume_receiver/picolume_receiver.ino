/**
 * @file picolume_receiver.ino
 * @brief PicoLume Receiver
 * @version 0.4.0
 *
 * Show format V5 with segments and keyframes
 * Show format V7 with custom effects, layers and blends (LayeredShow.h)
 * - Per-prop LED count, type, color order, and brightness cap
 * - 8 bytes per prop × 224 props = 1792 byte LUT
 */

#include <SPI.h>
#include <RH_RF69.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_NeoPixel.h>
#include <EEPROM.h>
#include <FatFS.h>
#include <FatFSUSB.h>
#include "hardware/watchdog.h"
#include "Keyframes.h"
#include "LayeredShow.h"
#include "LightTest.h"
#include <pico/unique_id.h>

// Forward declarations (required for Arduino's auto-prototype generator)
struct ShowHeader;
struct PropConfig;
struct ShowEvent;
void noteFrame(uint32_t began);
void updateDisplay();
void showBootStatus(const __FlashStringHelper *line1, const __FlashStringHelper *line2 = nullptr, int value = -1);

// ====================== DEBUG CONFIG =========================
// Set to 1 for verbose serial output, 0 for production (faster boot)
#define DEBUG_MODE 0

#if DEBUG_MODE
#define DEBUG_PRINT(x) Serial.print(x)
#define DEBUG_PRINTLN(x) Serial.println(x)
#define DEBUG_PRINTHEX(x) Serial.print(x, HEX)
#else
#define DEBUG_PRINT(x)
#define DEBUG_PRINTLN(x)
#define DEBUG_PRINTHEX(x)
#endif

// ====================== HARDWARE CONFIG ======================
#define PIN_LED_DATA 14
#define CONFIG_BUTTON_PIN 3
#define ENTER_BUTTON_PIN 15
#define OLED_SDA_PIN 4
#define OLED_SCL_PIN 5

#define RF69_FREQ 915.0
#define RF69_CS_PIN 17
#define RF69_INT_PIN 20
#define RF69_RST_PIN 21

// ====================== DEFAULT CONFIG =======================
#define DEFAULT_NUM_LEDS 164
#define DEFAULT_BRIGHTNESS 255
#define MAX_SAFE_LED_COUNT 4096

// ====================== CUSTOMIZATION =======================
#define RF_BITRATE 19
#define ENCRYPT_KEY "GoMarchingBand!!"

#define TOTAL_PROPS 20
#define MASK_ARRAY_SIZE 7
// Show file format supports 224 props (7 * 32-bit buckets).
// Even if your deployment uses fewer props, the LUT in show.bin is fixed-size.
#define SHOW_TOTAL_PROPS (MASK_ARRAY_SIZE * 32)
#define MAX_EVENTS 512

// ====================== TIMING CONSTANTS =====================
#define LONG_PRESS_MS 3000
#define PACKET_TIMEOUT_MS 3000
#define STRIP_TIMEOUT_MS 1800000UL // 30 minutes
#define USB_BOOT_CONFIRM_MS 250
#define SHOW_LOAD_INITIAL_SETTLE_MS 400
#define SHOW_LOAD_RETRY_DELAY_MS 400
#define SHOW_LOAD_RECOVERY_INTERVAL_MS 5000
#define RADIO_INIT_INITIAL_SETTLE_MS 200
#define RADIO_INIT_RETRY_DELAY_MS 400
#define RADIO_RECOVERY_INTERVAL_MS 3000

// ====================== EFFECT TYPES =========================
enum EffectType
{
    CMD_OFF = 0,
    CMD_SOLID_COLOR = 1,
    CMD_CAMERA_FLASH = 2,
    CMD_STROBE = 3,
    CMD_RAINBOW_CHASE = 4,
    CMD_RAINBOW_HOLD = 5,
    CMD_CHASE = 6,
    CMD_WIPE = 9,
    CMD_SCANNER = 10,
    CMD_METEOR = 11,
    CMD_FIRE = 12,
    CMD_HEARTBEAT = 13,
    CMD_GLITCH = 14,
    CMD_ENERGY = 15,
    CMD_SPARKLE = 16,
    CMD_BREATHE = 17,
    CMD_ALTERNATE = 18
};

// ====================== LED HARDWARE TYPES ===================
// These must match the Studio's LED_TYPES enum
enum LedType
{
    LED_WS2812B = 0,     // Most common addressable LED (800 KHz)
    LED_SK6812 = 1,      // Similar timing to WS2812B (800 KHz)
    LED_SK6812_RGBW = 2, // 4-channel RGBW (800 KHz)
    LED_WS2811 = 3,      // 400 KHz, often 12V, 3 LEDs per IC
    LED_WS2813 = 4,      // 800 KHz, backup data line
    LED_WS2815 = 5       // 12V version of WS2813, backup data line
};

// Color channel ordering - must match Studio's COLOR_ORDERS enum
// All 6 permutations of RGB supported by NeoPixel library
enum ColorOrder
{
    COLOR_GRB = 0, // WS2812B default (NEO_GRB)
    COLOR_RGB = 1, // NEO_RGB
    COLOR_BRG = 2, // NEO_BRG
    COLOR_RBG = 3, // NEO_RBG
    COLOR_GBR = 4, // NEO_GBR
    COLOR_BGR = 5  // NEO_BGR
};

// ====================== NEOPIXEL TYPE HELPER =================
// Convert LedType + ColorOrder enums to NeoPixel library flags
uint16_t getNeoPixelType(uint8_t ledType, uint8_t colorOrder)
{
    uint16_t colorFlags;
    uint16_t freqFlags = NEO_KHZ800; // Default for most LED types

    // WS2811 uses 400 KHz timing
    if (ledType == LED_WS2811)
    {
        freqFlags = NEO_KHZ400;
    }

    // Handle RGBW types (SK6812 RGBW) - 4 bytes per pixel
    if (ledType == LED_SK6812_RGBW)
    {
        switch (colorOrder)
        {
        case COLOR_GRB:
            colorFlags = NEO_GRBW;
            break;
        case COLOR_RGB:
            colorFlags = NEO_RGBW;
            break;
        case COLOR_BRG:
            colorFlags = NEO_BRGW;
            break;
        case COLOR_RBG:
            colorFlags = NEO_RBGW;
            break;
        case COLOR_GBR:
            colorFlags = NEO_GBRW;
            break;
        case COLOR_BGR:
            colorFlags = NEO_BGRW;
            break;
        default:
            colorFlags = NEO_GRBW;
            break;
        }
    }
    else
    {
        // Standard RGB types (3 bytes per pixel)
        switch (colorOrder)
        {
        case COLOR_GRB:
            colorFlags = NEO_GRB;
            break;
        case COLOR_RGB:
            colorFlags = NEO_RGB;
            break;
        case COLOR_BRG:
            colorFlags = NEO_BRG;
            break;
        case COLOR_RBG:
            colorFlags = NEO_RBG;
            break;
        case COLOR_GBR:
            colorFlags = NEO_GBR;
            break;
        case COLOR_BGR:
            colorFlags = NEO_BGR;
            break;
        default:
            colorFlags = NEO_GRB;
            break;
        }
    }

    return colorFlags + freqFlags;
}

// ====================== DATA STRUCTURES ======================
struct __attribute__((packed)) RadioPacket
{
    uint32_t packetCounter;
    uint32_t masterTime;
    uint8_t state;
    uint8_t hopCount;
    uint8_t sourceID;
};

struct __attribute__((packed)) ShowEvent
{
    uint32_t startTime;
    uint32_t duration;
    uint8_t effectType;
    uint8_t speed; // 0-255 mapped to 0.1-5.0
    uint8_t width; // 0-255 mapped to 0.0-1.0
    uint8_t flags; // bit 0: 1 = reverse direction
    uint32_t color;
    uint32_t color2;
    uint32_t targetMask[MASK_ARRAY_SIZE];
    uint16_t offset; // zero-based strip offset
    uint16_t count;  // zero for a whole strip
};
static_assert(sizeof(ShowEvent) == 52, "Unexpected v5 event layout");


struct __attribute__((packed)) ShowHeader
{
    uint32_t magic;
    uint16_t version;
    uint16_t eventCount;
    uint16_t keyCount;
    uint8_t reserved[6];
};

// PropConfig - V5 configuration (8 bytes each, 224 entries = 1792 bytes)
struct __attribute__((packed)) PropConfig
{
    uint16_t ledCount;     // Number of LEDs for this prop
    uint8_t ledType;       // LedType enum value
    uint8_t colorOrder;    // ColorOrder enum value
    uint8_t brightnessCap; // Max brightness (0-255) for this prop
    uint8_t reserved[3];   // Future use
};

// ====================== DEBUG HELPERS =========================
static const __FlashStringHelper *ledTypeName(uint8_t ledType)
{
    switch (ledType)
    {
    case LED_WS2812B:
        return F("WS2812B");
    case LED_SK6812:
        return F("SK6812");
    case LED_SK6812_RGBW:
        return F("SK6812_RGBW");
    case LED_WS2811:
        return F("WS2811");
    case LED_WS2813:
        return F("WS2813");
    case LED_WS2815:
        return F("WS2815");
    default:
        return F("UNKNOWN");
    }
}

static const __FlashStringHelper *colorOrderName(uint8_t order)
{
    switch (order)
    {
    case COLOR_GRB:
        return F("GRB");
    case COLOR_RGB:
        return F("RGB");
    case COLOR_BRG:
        return F("BRG");
    case COLOR_RBG:
        return F("RBG");
    case COLOR_GBR:
        return F("GBR");
    case COLOR_BGR:
        return F("BGR");
    default:
        return F("UNKNOWN");
    }
}

static void printShowConfig(const ShowHeader &header, uint8_t id, const PropConfig &cfg)
{
    Serial.println();
    Serial.println(F("=== PicoLume show.bin parsed settings ==="));
    Serial.print(F("Header: magic=0x"));
    Serial.print(header.magic, HEX);
    Serial.print(F(" version="));
    Serial.print(header.version);
    Serial.print(F(" events="));
    Serial.println(header.eventCount);

    Serial.print(F("Prop ID: "));
    Serial.println(id);

    Serial.print(F("PropConfig: ledCount="));
    Serial.print(cfg.ledCount);
    Serial.print(F(" ledType="));
    Serial.print(cfg.ledType);
    Serial.print(F(" ("));
    Serial.print(ledTypeName(cfg.ledType));
    Serial.print(F(") colorOrder="));
    Serial.print(cfg.colorOrder);
    Serial.print(F(" ("));
    Serial.print(colorOrderName(cfg.colorOrder));
    Serial.print(F(") brightnessCap="));
    Serial.println(cfg.brightnessCap);

    const bool rgbw = (cfg.ledType == LED_SK6812_RGBW);
    Serial.print(F("Derived: rgbw="));
    Serial.print(rgbw ? F("true") : F("false"));
    Serial.print(F(" neoPixelType=0x"));
    Serial.println(getNeoPixelType(cfg.ledType, cfg.colorOrder), HEX);
    Serial.println(F("========================================="));
    Serial.println();
}

// ====================== HARDWARE OBJECTS =====================
Adafruit_NeoPixel strip(DEFAULT_NUM_LEDS, PIN_LED_DATA, NEO_RGB + NEO_KHZ800);
Adafruit_SSD1306 display(128, 32, &Wire, -1);
RH_RF69 driver(RF69_CS_PIN, RF69_INT_PIN);

void showBootStatus(const __FlashStringHelper *line1, const __FlashStringHelper *line2, int value)
{
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.print(line1);
    if (value >= 0)
    {
        display.print(value);
    }
    if (line2)
    {
        display.setCursor(0, 12);
        display.print(line2);
    }
    display.display();
}

// ====================== SHOW DATA ============================
ShowEvent showSchedule[MAX_EVENTS];
AnimationTable<MAX_EVENTS> animations;
layered::Player layers;
bool layeredShow = false; // Set by the header of the loaded file
int scheduledIndex = -1;
// This prop's hardware configuration (from the v5 lookup table)
PropConfig myConfig = {
    DEFAULT_NUM_LEDS,   // ledCount
    LED_WS2812B,        // ledType
    COLOR_GRB,          // colorOrder
    DEFAULT_BRIGHTNESS, // brightnessCap
    {0, 0, 0}           // reserved
};
int showLength = 0;
uint32_t showEndTime = 0; // Calculated end time of last event
uint16_t numLeds = DEFAULT_NUM_LEDS;

// ====================== RUNTIME STATE ========================
uint8_t propID = 1;
uint32_t currentShowTime = 0;
bool isShowPlaying = false;
bool radioInitialized = false;
bool showLoaded = false;
bool isRGBW = false; // Set true for SK6812_RGBW strips
bool showFileMissing = false;

// Mode flags
bool inTestMode = false;
bool inSetupMode = false;

// Timing
unsigned long lastPacketTime = 0;
unsigned long lastActiveAnimationTime = 0;
unsigned long lastAnimationTime = 0;
unsigned long lastDisplayUpdateTime = 0;
unsigned long lastShowLoadAttemptTime = 0;
unsigned long lastRadioInitAttemptTime = 0;
int16_t lastRSSI = 0;

// Animation state
uint16_t animationStep = 0;
unsigned long lastLocalMillis = 0;
bool packetReceivedThisFrame = false; // Prevents double-advancing time

// Current effect state
uint8_t currentEffectType = CMD_OFF;
uint32_t currentEffectStart = 0;
uint32_t currentEffectDuration = 0;
uint32_t currentEffectColor = 0;
uint32_t currentEffectColor2 = 0;
float currentEffectSpeed = 0; // Units of 1/50, interpolated for animations
float currentEffectWidth = 0; // Units of 1/255
uint8_t currentEffectFlags = 0;        // bit 0 = reverse direction
uint8_t lastRenderedEffectType = 0xFF; // Used to detect OFF transitions reliably

// Frame management
bool frameDirty = false;
bool stripIsOff = true;
bool showEndReported = false; // One-shot flag for show end message

static inline void markDirty()
{
    frameDirty = true;
    stripIsOff = false;
}
static inline void markAllOff()
{
    stripIsOff = true;
    frameDirty = true;
}
static inline void showIfDirty()
{
    if (frameDirty)
    {
        strip.show();
        frameDirty = false;
    }
}

// Button state
volatile bool buttonPressFlag = false;
volatile unsigned long buttonPressTime = 0;
unsigned long buttonDownTime = 0;
bool buttonWasDown = false;
bool longPressHandled = false;

// USB state
volatile bool usbWasPlugged = false;
volatile bool usbUnplugged = false;

// ====================== BUTTON ISR ===========================
void button_isr()
{
    static unsigned long last_interrupt_time = 0;
    unsigned long interrupt_time = millis();
    if (interrupt_time - last_interrupt_time > 200)
    {
        buttonPressFlag = true;
        buttonPressTime = interrupt_time;
    }
    last_interrupt_time = interrupt_time;
}

// ====================== UTILITY FUNCTIONS ====================
void savePropID(uint8_t id)
{
    EEPROM.write(0, id);
    EEPROM.commit();
}

uint8_t loadPropID()
{
    uint8_t id = EEPROM.read(0);
    if (id < 1 || id > TOTAL_PROPS)
    {
        id = 1;
        savePropID(id);
    }
    return id;
}

// Dim a packed RGB color by a brightness factor (0.0-1.0).
// Works on raw RGB values, then converts through makeColor() for RGBW support.
uint32_t dimColor(uint32_t packedRGB, float brightness)
{
    if (brightness <= 0)
        return 0;
    if (brightness >= 1)
        return makeColorFromPacked(packedRGB);
    uint8_t r = (uint8_t)((packedRGB >> 16) & 0xFF);
    uint8_t g = (uint8_t)((packedRGB >> 8) & 0xFF);
    uint8_t b = (uint8_t)(packedRGB & 0xFF);
    return makeColor((uint8_t)(r * brightness), (uint8_t)(g * brightness), (uint8_t)(b * brightness));
}

// Convert RGB to RGBW by extracting white component
// For RGBW strips, this makes whites appear more natural
uint32_t makeColor(uint8_t r, uint8_t g, uint8_t b)
{
    if (!isRGBW)
    {
        return strip.Color(r, g, b);
    }
    // Derive white from minimum of R, G, B
    uint8_t w = min(r, min(g, b));
    return strip.Color(r - w, g - w, b - w, w);
}

// Overload for packed RGB color (from event data)
uint32_t makeColorFromPacked(uint32_t rgb)
{
    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;
    return makeColor(r, g, b);
}

// ====================== USB CALLBACKS ========================
void plugCallback(uint32_t data) { usbWasPlugged = true; }
void unplugCallback(uint32_t data) { usbUnplugged = true; }

bool shouldEnterUSBModeOnBoot()
{
    if (digitalRead(CONFIG_BUTTON_PIN) != LOW)
    {
        return false;
    }

    unsigned long holdStart = millis();
    while (millis() - holdStart < USB_BOOT_CONFIRM_MS)
    {
        if (digitalRead(CONFIG_BUTTON_PIN) != LOW)
        {
            return false;
        }
        delay(10);
    }

    return true;
}

// ====================== SHOW FILE LOADING ====================
bool loadShowFromFlash()
{
    File f = FatFS.open("/show.bin", "r");
    if (!f)
    {
        showFileMissing = true;
        Serial.println(F("No show.bin found"));
        return false;
    }

    showFileMissing = false;

    ShowHeader header;
    if (f.read((uint8_t *)&header, sizeof(header)) != sizeof(header))
    {
        Serial.println(F("Failed to read header"));
        f.close();
        return false;
    }

    if (header.magic != 0x5049434F)
    {
        Serial.println(F("Invalid file magic"));
        f.close();
        return false;
    }

    // Never fall back to what an earlier file left behind.
    layers.clear();
    layeredShow = header.version == layered::VERSION;
    showLength = 0;
    showEndTime = 0;

    if ((header.version != 5 && !layeredShow) || header.eventCount > MAX_EVENTS)
    {
        Serial.print(F("Unsupported version: "));
        Serial.print(header.version);
        Serial.println(F(" (requires V5 or V7, at most 512 events)"));
        f.close();
        return false;
    }

    size_t minimumShowSize = sizeof(ShowHeader) + (SHOW_TOTAL_PROPS * sizeof(PropConfig));
    const size_t recordSize = sizeof(ShowEvent);
    const uint16_t keyCount = header.keyCount;
    size_t expectedEventBytes = (size_t)header.eventCount * recordSize;
    size_t fileSize = f.size();
    if (fileSize < minimumShowSize || fileSize < (minimumShowSize + expectedEventBytes))
    {
        Serial.print(F("show.bin truncated or incomplete (size="));
        Serial.print(fileSize);
        Serial.print(F(", expected at least "));
        Serial.print(minimumShowSize + expectedEventBytes);
        Serial.println(F(")"));
        f.close();
        return false;
    }

    // V5 LUT (8 bytes per prop = 1792 bytes total)
    // Seek to our prop's PropConfig entry (propID is 1-based)
    size_t propConfigOffset = sizeof(ShowHeader) + (propID - 1) * sizeof(PropConfig);
    DEBUG_PRINT(F("Seeking to PropConfig at offset: "));
    DEBUG_PRINT(propConfigOffset);
    DEBUG_PRINT(F(" (header="));
    DEBUG_PRINT(sizeof(ShowHeader));
    DEBUG_PRINT(F(" + ("));
    DEBUG_PRINT(propID);
    DEBUG_PRINT(F("-1) * "));
    DEBUG_PRINT(sizeof(PropConfig));
    DEBUG_PRINTLN(F(")"));

    if (!f.seek(propConfigOffset))
    {
        Serial.println(F("Failed to seek to PropConfig"));
        f.close();
        return false;
    }

    // Read raw bytes first for debugging
    uint8_t rawConfig[8];
    if (f.read(rawConfig, 8) != 8)
    {
        Serial.println(F("Failed to read PropConfig bytes"));
        f.close();
        return false;
    }

    DEBUG_PRINT(F("Raw PropConfig bytes: "));
#if DEBUG_MODE
    for (int i = 0; i < 8; i++)
    {
        if (rawConfig[i] < 0x10)
            DEBUG_PRINT(F("0"));
        DEBUG_PRINTHEX(rawConfig[i]);
        DEBUG_PRINT(F(" "));
    }
    DEBUG_PRINTLN(F(""));
    DEBUG_PRINT(F("  [0-1] LedCount: "));
    DEBUG_PRINTLN(rawConfig[0] | (rawConfig[1] << 8));
    DEBUG_PRINT(F("  [2]   LedType: "));
    DEBUG_PRINTLN(rawConfig[2]);
    DEBUG_PRINT(F("  [3]   ColorOrder: "));
    DEBUG_PRINTLN(rawConfig[3]);
    DEBUG_PRINT(F("  [4]   BrightnessCap: "));
    DEBUG_PRINTLN(rawConfig[4]);
#endif

    // Copy to struct
    memcpy(&myConfig, rawConfig, sizeof(PropConfig));
    if (myConfig.ledCount == 0 || myConfig.ledCount > MAX_SAFE_LED_COUNT)
    {
        Serial.print(F("Invalid ledCount in PropConfig: "));
        Serial.println(myConfig.ledCount);
        f.close();
        return false;
    }
    if (myConfig.ledType > LED_WS2815)
    {
        Serial.print(F("Invalid ledType in PropConfig: "));
        Serial.println(myConfig.ledType);
        f.close();
        return false;
    }
    if (myConfig.colorOrder > COLOR_BGR)
    {
        Serial.print(F("Invalid colorOrder in PropConfig: "));
        Serial.println(myConfig.colorOrder);
        f.close();
        return false;
    }
    numLeds = myConfig.ledCount;
#if DEBUG_MODE
    printShowConfig(header, propID, myConfig);
#endif

    // The header decides which player loads. A failed load never tries the other one.
    if (layeredShow)
    {
        bool loaded = layers.load(f, propID, numLeds);
        f.close();
        if (!loaded)
        {
            Serial.println(F("Invalid V7 show.bin"));
            return false;
        }
        showLength = layers.clipCount;
        showEndTime = layers.endMs;
        return true;
    }

    // Seek past entire LUT to events section
    if (!f.seek(sizeof(ShowHeader) + SHOW_TOTAL_PROPS * sizeof(PropConfig)))
    {
        Serial.println(F("Failed to seek to events section"));
        f.close();
        return false;
    }

    DEBUG_PRINT(F("Config: LEDs="));
    DEBUG_PRINT(numLeds);
    DEBUG_PRINT(F(" Type="));
    DEBUG_PRINT(myConfig.ledType);
    DEBUG_PRINT(F(" Order="));
    DEBUG_PRINT(myConfig.colorOrder);
    DEBUG_PRINT(F(" Cap="));
    DEBUG_PRINTLN(myConfig.brightnessCap);
    // Never schedule a partially read or invalid group.
    showLength = 0;

    DEBUG_PRINT(F("ID "));
    DEBUG_PRINT(propID);
    DEBUG_PRINT(F(" -> "));
    DEBUG_PRINT(numLeds);
    DEBUG_PRINTLN(F(" LEDs"));

    // Read Events and calculate show end time FOR THIS PROP ONLY
    showEndTime = 0;
    uint8_t bucketIndex = (propID - 1) / 32;
    uint32_t bitMask = (1UL << ((propID - 1) % 32));
    int eventsForThisProp = 0;

    DEBUG_PRINT(F("Prop "));
    DEBUG_PRINT(propID);
    DEBUG_PRINT(F(" -> bucket["));
    DEBUG_PRINT(bucketIndex);
    DEBUG_PRINT(F("] mask=0x"));
    DEBUG_PRINTLN(bitMask);

    int first = -1;
    uint16_t nextOffset = 0;
    for (int i = 0; i < header.eventCount; i++)
    {
        ShowEvent &e = showSchedule[i];

        if (f.read((uint8_t *)&e, recordSize) != recordSize)
        {
            DEBUG_PRINT(F("Failed to read event "));
            DEBUG_PRINTLN(i);
            f.close();
            return false;
        }
        // A segmented step is an uninterrupted run covering this prop exactly once.
        if (first >= 0 && (!e.count || e.startTime != showSchedule[first].startTime ||
            e.duration != showSchedule[first].duration ||
            memcmp(e.targetMask, showSchedule[first].targetMask, sizeof(e.targetMask)) != 0))
        {
            f.close();
            return false;
        }
        if (showSchedule[i].targetMask[bucketIndex] & bitMask)
        {
            if (e.offset != nextOffset || (uint32_t)e.offset + e.count > numLeds ||
                !e.duration || e.startTime > UINT32_MAX - e.duration ||
                (e.count && (!e.effectType || e.effectType == 7 || e.effectType == 8 || e.effectType > CMD_ALTERNATE)))
            {
                f.close();
                return false;
            }
            if (e.count)
            {
                if (!nextOffset) first = i;
                nextOffset += e.count;
                if (nextOffset == numLeds)
                {
                    nextOffset = 0;
                    first = -1;
                }
            }
            eventsForThisProp++;
            uint32_t eventEnd = showSchedule[i].startTime + showSchedule[i].duration;
            DEBUG_PRINT(F("  Event "));
            DEBUG_PRINT(i);
            DEBUG_PRINT(F(": start="));
            DEBUG_PRINT(showSchedule[i].startTime);
            DEBUG_PRINT(F(" dur="));
            DEBUG_PRINT(showSchedule[i].duration);
            DEBUG_PRINT(F(" end="));
            DEBUG_PRINTLN(eventEnd);
            if (eventEnd > showEndTime)
            {
                showEndTime = eventEnd;
            }
        }
    }

    if (nextOffset || !animations.load(f, keyCount, header.eventCount))
    {
        f.close();
        return false;
    }
    showLength = header.eventCount;
    DEBUG_PRINT(F("Events targeting prop "));
    DEBUG_PRINT(propID);
    DEBUG_PRINT(F(": "));
    DEBUG_PRINTLN(eventsForThisProp);
    DEBUG_PRINT(F("Show end time: "));
    DEBUG_PRINT(showEndTime);
    DEBUG_PRINTLN(F(" ms"));

    if (showEndTime == 0 && showLength > 0)
    {
        DEBUG_PRINTLN(F("WARNING: No events target this prop! Check show.bin targetMask."));
    }

    f.close();
    return true;
}

// Retry wrapper for loadShowFromFlash()
// Helps handle cases where filesystem hasn't fully settled after USB write
bool loadShowFromFlashWithRetry(int maxAttempts = 3)
{
    showBootStatus(F("Loading show..."), F("Waiting for FS"));
    delay(SHOW_LOAD_INITIAL_SETTLE_MS);

    for (int attempt = 1; attempt <= maxAttempts; attempt++)
    {
        DEBUG_PRINT(F("Load attempt "));
        DEBUG_PRINT(attempt);
        DEBUG_PRINT(F("/"));
        DEBUG_PRINTLN(maxAttempts);

        showBootStatus(F("Loading show..."), F("Attempt "), attempt);

        bool mounted = FatFS.begin();
        if (!mounted)
        {
            Serial.println(F("FatFS mount failed during show load"));
        }
        else
        {
            bool loaded = loadShowFromFlash();
            FatFS.end();
            if (loaded)
            {
                if (attempt > 1)
                {
                    DEBUG_PRINT(F("Success on attempt "));
                    DEBUG_PRINTLN(attempt);
                }
                return true;
            }
        }

        if (attempt < maxAttempts)
        {
            DEBUG_PRINTLN(F("Retrying after delay..."));
            showBootStatus(F("Loading show..."), F("Retrying..."));
            delay(SHOW_LOAD_RETRY_DELAY_MS * attempt);
        }
    }

    DEBUG_PRINTLN(F("All load attempts failed"));
    return false;
}

void applyStripConfiguration()
{
    isRGBW = (myConfig.ledType == LED_SK6812_RGBW);
    uint16_t neoPixelType = getNeoPixelType(myConfig.ledType, myConfig.colorOrder);

    DEBUG_PRINTLN(F(""));
    DEBUG_PRINTLN(F("=== STRIP CONFIGURATION ==="));
    DEBUG_PRINT(F("LED Type: "));
    DEBUG_PRINT(myConfig.ledType);
    DEBUG_PRINT(F(" ("));
    DEBUG_PRINT(ledTypeName(myConfig.ledType));
    DEBUG_PRINTLN(F(")"));
    DEBUG_PRINT(F("Color Order: "));
    DEBUG_PRINT(myConfig.colorOrder);
    DEBUG_PRINT(F(" ("));
    DEBUG_PRINT(colorOrderName(myConfig.colorOrder));
    DEBUG_PRINTLN(F(")"));
    DEBUG_PRINT(F("NeoPixel Type Flags: 0x"));
    DEBUG_PRINTHEX(neoPixelType);
    DEBUG_PRINTLN(F(""));
    DEBUG_PRINT(F("LED Count: "));
    DEBUG_PRINTLN(numLeds);
    DEBUG_PRINT(F("Brightness Cap: "));
    DEBUG_PRINTLN(myConfig.brightnessCap);
    DEBUG_PRINT(F("RGBW Mode: "));
    DEBUG_PRINTLN(isRGBW ? F("YES") : F("NO"));
    DEBUG_PRINTLN(F("==========================="));
    DEBUG_PRINTLN(F(""));

    strip.updateType(neoPixelType);
    strip.updateLength(numLeds);
    strip.setBrightness(myConfig.brightnessCap);
    strip.clear();
    markAllOff();
    showIfDirty();
}

void pulseRadioReset()
{
    pinMode(RF69_RST_PIN, OUTPUT);
    digitalWrite(RF69_RST_PIN, LOW);
    delay(10);
    digitalWrite(RF69_RST_PIN, HIGH);
    delay(10);
    digitalWrite(RF69_RST_PIN, LOW);
    delay(10);
}

bool configureRadioModem()
{
#if RF_BITRATE == 2
    return driver.setModemConfig(RH_RF69::FSK_Rb2Fd5);
#elif RF_BITRATE == 57
    return driver.setModemConfig(RH_RF69::GFSK_Rb57_6Fd120);
#elif RF_BITRATE == 125
    return driver.setModemConfig(RH_RF69::GFSK_Rb125Fd125);
#elif RF_BITRATE == 250
    return driver.setModemConfig(RH_RF69::GFSK_Rb250Fd250);
#else
    return driver.setModemConfig(RH_RF69::GFSK_Rb19_2Fd38_4);
#endif
}

bool initializeRadioOnce()
{
    pulseRadioReset();
    SPI.end();
    delay(5);
    SPI.begin();

    if (!driver.init())
    {
        Serial.println(F("Radio init failed!"));
        return false;
    }
    if (!driver.setFrequency(RF69_FREQ))
    {
        Serial.println(F("Set frequency failed!"));
        return false;
    }
    if (!configureRadioModem())
    {
        Serial.println(F("Set modem config failed!"));
        return false;
    }

    driver.setEncryptionKey((uint8_t *)ENCRYPT_KEY);
    driver.setTxPower(20, true);
    return true;
}

bool initializeRadioWithRetry(int maxAttempts = 3)
{
    showBootStatus(F("Starting radio..."), F("Waiting for RF"));
    delay(RADIO_INIT_INITIAL_SETTLE_MS);

    for (int attempt = 1; attempt <= maxAttempts; attempt++)
    {
        DEBUG_PRINT(F("Radio init attempt "));
        DEBUG_PRINT(attempt);
        DEBUG_PRINT(F("/"));
        DEBUG_PRINTLN(maxAttempts);

        showBootStatus(F("Starting radio..."), F("Attempt "), attempt);

        if (initializeRadioOnce())
        {
            if (attempt > 1)
            {
                Serial.print(F("Radio recovered on attempt "));
                Serial.println(attempt);
            }
            return true;
        }

        if (attempt < maxAttempts)
        {
            showBootStatus(F("Starting radio..."), F("Retrying..."));
            delay(RADIO_INIT_RETRY_DELAY_MS * attempt);
        }
    }

    return false;
}

void recoverShowIfNeeded(unsigned long now)
{
    if (showLoaded || showFileMissing || (now - lastShowLoadAttemptTime < SHOW_LOAD_RECOVERY_INTERVAL_MS))
    {
        return;
    }

    lastShowLoadAttemptTime = now;
    if (loadShowFromFlashWithRetry(2))
    {
        showLoaded = true;
        applyStripConfiguration();
        updateDisplay();
        Serial.println(F("Recovered show.bin after boot"));
    }
}

void recoverRadioIfNeeded(unsigned long now)
{
    if (radioInitialized || (now - lastRadioInitAttemptTime < RADIO_RECOVERY_INTERVAL_MS))
    {
        return;
    }

    lastRadioInitAttemptTime = now;
    if (initializeRadioWithRetry(2))
    {
        radioInitialized = true;
        updateDisplay();
    }
}

// ====================== USB MASS STORAGE MODE ================
void runUSBMode()
{
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(28, 0);
    display.println(F("USB MODE"));
    display.setCursor(16, 12);
    display.println(F("Copy show.bin"));
    display.setCursor(16, 24);
    display.println(F("then eject"));
    display.display();

    // *** FIX: Handle mount failure by formatting ***
    if (!FatFS.begin())
    {
        Serial.println(F("FatFS mount failed in USB mode, formatting..."));
        display.clearDisplay();
        display.setCursor(0, 0);
        display.println(F("FS Corrupted!"));
        display.setCursor(0, 12);
        display.println(F("Formatting..."));
        display.display();
        strip.setPixelColor(0, strip.Color(255, 165, 0)); // Orange = formatting
        strip.show();

        FatFS.format();
        delay(500);

        if (!FatFS.begin())
        {
            // Still failing after format - likely hardware issue
            Serial.println(F("Format failed - hardware issue?"));
            display.clearDisplay();
            display.setCursor(0, 0);
            display.println(F("FORMAT FAILED!"));
            display.setCursor(0, 16);
            display.println(F("Hardware issue?"));
            display.display();

            // Blink red forever
            while (true)
            {
                strip.setPixelColor(0, strip.Color(50, 0, 0));
                strip.show();
                delay(500);
                strip.setPixelColor(0, 0);
                strip.show();
                delay(500);
            }
        }

        // Format succeeded
        display.clearDisplay();
        display.setCursor(0, 0);
        display.println(F("Format OK!"));
        display.setCursor(0, 12);
        display.println(F("Starting USB..."));
        display.display();
        strip.setPixelColor(0, strip.Color(0, 50, 0)); // Green = success
        strip.show();
        delay(1000);
    }

    FatFSUSB.onPlug(plugCallback);
    FatFSUSB.onUnplug(unplugCallback);

    // Ensure Studio can reliably detect the drive on first use.
    // Studio's uploader looks for INDEX.HTM or an existing show.bin on the mounted volume.
    // Creating these files is non-destructive (we only create them if missing).
    {
        File f = FatFS.open("/show.bin", "r");
        if (!f)
        {
            File wf = FatFS.open("/show.bin", "w");
            if (wf)
                wf.close();
        }
        else
        {
            f.close();
        }

        File idx = FatFS.open("/INDEX.HTM", "r");
        if (!idx)
        {
            File widx = FatFS.open("/INDEX.HTM", "w");
            if (widx)
            {
                widx.println(F("<!doctype html>"));
                widx.println(F("<html><head><meta charset=\"utf-8\"><title>PicoLume Receiver</title></head>"));
                widx.println(F("<body><h1>PicoLume Receiver</h1><p>USB upload volume.</p></body></html>"));
                widx.close();
            }
        }
        else
        {
            idx.close();
        }
    }
    // Write identity before giving the mounted volume to the host.
    char board[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    pico_get_unique_board_id_string(board, sizeof(board));
    File info = FatFS.open("/PICOLUME.TXT", "w");
    if (info) {
        info.printf("source=device\nprop=%u\nfirmware=0.4.0\nformat=5\nformats=5,7\nboard=%s\n", unsigned(propID), board);
        info.close();
    }
    display.clearDisplay();
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.print(F("USB v5 v7  Prop #"));
    display.println(propID);
    display.println(F("Firmware 0.4.0"));
    display.println(board);
    display.display();
    FatFSUSB.begin();
    char command[96];
    size_t used = 0;
    bool overflow = false;
    LightTest test{};
    uint32_t started = 0, lastFrame = 0;

    Serial.println(F("USB Mass Storage mode active"));
    bool ledState = false;
    unsigned long lastBlink = 0;

    while (true)
    {
        if (test.pattern && millis() - started >= LightTest::duration) {
            test.pattern = 0;
            strip.clear();
            strip.show();
        }
        if (test.pattern && millis() - lastFrame >= 32) {
            lastFrame = millis();
            strip.clear();
            const uint32_t color = makeColorFromPacked(test.rgb);
            for (unsigned i = 0; i < test.count; ++i)
                if (test.lit(i, lastFrame - started)) strip.setPixelColor(test.offset + i, color);
            strip.show();
        }
        if (!test.pattern && millis() - lastBlink > 500)
        {
            ledState = !ledState;
            strip.setPixelColor(0, ledState ? strip.Color(0, 0, 50) : 0);
            strip.show();
            lastBlink = millis();
        }

        for (unsigned n = 0; n < 96 && Serial.available(); ++n)
        {
            char c = Serial.read();
            if (c == '\n') {
                command[used] = 0;
                LightTest next{};
                if (!overflow && next.parse(command, board, propID)) {
                    strip.clear();
                    strip.show();
                    if (next.pattern) {
                        isRGBW = next.type == LED_SK6812_RGBW;
                        strip.updateType(getNeoPixelType(next.type, next.order));
                        strip.updateLength(next.total);
                        strip.setBrightness(next.cap < 24 ? next.cap : 24);
                    }
                    if (!next.pattern || strip.numPixels() == next.total) {
                        test = next;
                        started = millis();
                        Serial.printf("OK5 %s %u %u\n", board, unsigned(propID), test.pattern);
                    } else {
                        test.pattern = 0;
                        Serial.println(F("ERR5"));
                    }
                }
                used = 0;
                overflow = false;
            }
            else if (!used && !overflow && (c == 'r' || c == 'R'))
            {
                display.clearDisplay();
                display.setTextSize(1);
                display.setCursor(10, 0);
                display.println(F("SYNCING..."));
                display.display();
                strip.setPixelColor(0, strip.Color(255, 255, 0)); // Yellow
                strip.show();

                // Stop USB mass storage - forces host to flush
                FatFSUSB.end();
                delay(500);

                // Unmount filesystem cleanly
                FatFS.end();
                delay(200);

                display.clearDisplay();
                display.setTextSize(2);
                display.setCursor(10, 8);
                display.println(F("REBOOTING"));
                display.display();
                strip.setPixelColor(0, strip.Color(255, 0, 0));
                strip.show();
                delay(500);

                watchdog_reboot(0, 0, 100);
                while (true)
                    ;
            }
            else if (c != '\r') {
                if (used + 1 < sizeof(command)) command[used++] = c;
                else overflow = true;
            }
        }

        if (usbUnplugged)
        {
            display.clearDisplay();
            display.setTextSize(1);
            display.setCursor(10, 0);
            display.println(F("SYNCING..."));
            display.display();
            strip.setPixelColor(0, strip.Color(255, 255, 0)); // Yellow
            strip.show();

            // Stop USB mass storage - forces host to flush
            FatFSUSB.end();
            delay(500);

            // Unmount filesystem cleanly
            FatFS.end();
            delay(200);

            display.clearDisplay();
            display.setTextSize(2);
            display.setCursor(10, 8);
            display.println(F("EJECTED!"));
            display.display();
            strip.setPixelColor(0, strip.Color(0, 50, 0));
            strip.show();
            delay(500);

            watchdog_reboot(0, 0, 100);
            while (true)
            {
                delay(10);
            }
        }
        delay(10);
    }
}

// ====================== SETUP MODE ===========================
void handleSetupMode()
{
    uint8_t tempPropID = propID;
    unsigned long pressStartTime = 0;
    bool isPressed = false;
    bool lastIsPressed = false;

    inSetupMode = true;
    while (true)
    {
        display.clearDisplay();
        display.setTextSize(1);
        display.setTextColor(SSD1306_WHITE);
        display.setCursor(34, 0);
        display.print(F("Setup Mode"));
        display.setTextSize(3);
        if (tempPropID < 10)
        {
            display.setCursor(56, 9);
        }
        else if (tempPropID < 100)
        {
            display.setCursor(47, 9);
        }
        else
        {
            display.setCursor(38, 9);
        }
        display.print(tempPropID);
        display.display();

        isPressed = (digitalRead(CONFIG_BUTTON_PIN) == LOW);

        if (isPressed && !lastIsPressed)
        {
            pressStartTime = millis();
        }

        if (!isPressed && lastIsPressed)
        {
            tempPropID++;
            if (tempPropID > TOTAL_PROPS)
            {
                tempPropID = 1;
            }
        }

        if (isPressed && (millis() - pressStartTime > LONG_PRESS_MS))
        {
            propID = tempPropID;
            savePropID(propID);

            display.clearDisplay();
            display.setTextSize(2);
            display.setCursor(18, 8);
            display.print(F("SAVED!"));
            display.display();

            for (int i = 0; i < 3; i++)
            {
                strip.fill(strip.Color(0, 255, 0));
                strip.show();
                delay(150);
                strip.clear();
                strip.show();
                delay(150);
            }
            watchdog_reboot(0, 0, 100);
            while (true)
            {
                delay(10);
            }
        }
        lastIsPressed = isPressed;
        delay(20);
    }
}

// ====================== FRAME RATE ===========================
// Shown while a show plays, so a slow design is visible on the prop itself.
uint16_t framesPerSecond = 0;
void noteFrame(uint32_t began)
{
    static uint32_t frames = 0, drawMost = 0, gapMost = 0, last = 0, since = 0;
    drawMost = max(drawMost, (uint32_t)(micros() - began));
    const uint32_t gap = began - last;
    last = began;
    // A long gap means that the show was stopped, not a slow frame.
    if (gap > 1000000)
    {
        frames = drawMost = gapMost = 0;
        since = began;
        return;
    }
    gapMost = max(gapMost, gap);
    frames++;
    if (began - since < 1000000) return;
    framesPerSecond = frames * 1000000ULL / (began - since);
    if (Serial)
        Serial.printf("FRAMES v%d t=%lu fps=%u draw_max_us=%lu frame_max_us=%lu free_heap=%d\n", layeredShow ? 7 : 5,
                      (unsigned long)currentShowTime, framesPerSecond, (unsigned long)drawMost, (unsigned long)gapMost,
                      rp2040.getFreeHeap());
    frames = drawMost = gapMost = 0;
    since = began;
}

// ====================== DISPLAY UPDATE =======================
void updateDisplay()
{
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.print(F("ID:"));
    display.print(propID);
    display.print(F(" E:"));
    display.print(showLength);

    display.setCursor(64, 0);
    display.print(F("RSSI:"));
    display.print(lastRSSI);

    display.setCursor(0, 10);
    if (inSetupMode)
    {
        display.print(F("MODE: SETUP"));
    }
    else if (inTestMode)
    {
        display.print(F("MODE: TEST"));
    }
    else if (!showLoaded)
    {
        display.print(F("MODE: NO SHOW"));
    }
    else if (millis() - lastPacketTime > PACKET_TIMEOUT_MS)
    {
        display.print(F("MODE: NO SIGNAL"));
    }
    else
    {
        display.print(F("MODE: READY"));
    }

    if (isShowPlaying && !inTestMode && showLoaded)
    {
        display.setCursor(92, 10);
        display.print(framesPerSecond);
        display.print(F("fps"));
    }

    display.setCursor(0, 20);
    uint32_t s = currentShowTime / 1000;
    uint32_t ms = (currentShowTime % 1000) / 10;
    display.print(F("TC: "));
    if (s < 10)
    {
        display.print(F("0"));
    }
    display.print(s);
    display.print(F(":"));
    if (ms < 10)
    {
        display.print(F("0"));
    }
    display.print(ms);

    display.print(isShowPlaying ? F(" PLAY") : F(" STOP"));
    display.display();
}

// ====================== TEST MODE ANIMATION ==================
void animationRainbowChase()
{
    if (millis() - lastAnimationTime < 30)
        return;
    lastAnimationTime = millis();

    const int bandWidth = 20;
    const int numColors = 4;
    // Compute palette dynamically for RGBW support
    uint32_t palette[numColors] = {
        makeColor(255, 0, 0),
        makeColor(255, 255, 0),
        makeColor(0, 0, 255),
        makeColor(255, 255, 255)};
    animationStep++;
    for (uint16_t i = 0; i < strip.numPixels(); i++)
    {
        int colorIndex = ((i + animationStep) / bandWidth) % numColors;
        strip.setPixelColor(i, palette[colorIndex]);
    }
    markDirty();
}

// ====================== SCHEDULER ============================
void selectEffect(const ShowEvent &e)
{
    currentEffectType = e.effectType;
    currentEffectStart = e.startTime;
    currentEffectDuration = e.duration;
    currentEffectColor = e.color;
    currentEffectColor2 = e.color2;
    currentEffectSpeed = e.speed;
    currentEffectWidth = e.width;
    currentEffectFlags = e.flags;
}

void checkSchedule()
{
    scheduledIndex = -1;
    if (showLength == 0)
    {
        currentEffectType = CMD_OFF;
        return;
    }

    bool eventFound = false;
    int16_t selectedIndex = -1;
    uint8_t bucketIndex = (propID - 1) / 32;
    uint32_t bitMask = (1UL << ((propID - 1) % 32));

    for (int i = 0; i < showLength; i++)
    {
        ShowEvent *e = &showSchedule[i];
        if (currentShowTime >= e->startTime && currentShowTime < (e->startTime + e->duration))
        {
            if (e->targetMask[bucketIndex] & bitMask)
            {
                scheduledIndex = i;
                selectEffect(*e);
                selectedIndex = (int16_t)i;
                eventFound = true;
                lastActiveAnimationTime = millis();

                // Debug: specifically log when OFF event is selected
                if (e->effectType == CMD_OFF)
                {
                    static uint32_t lastOffEventLog = 0;
                    if (currentShowTime - lastOffEventLog > 200)
                    {
                        DEBUG_PRINT(F("[Schedule] t="));
                        DEBUG_PRINT(currentShowTime);
                        DEBUG_PRINT(F("ms -> FOUND OFF EVENT #"));
                        DEBUG_PRINT(i);
                        DEBUG_PRINT(F(" ("));
                        DEBUG_PRINT(e->startTime);
                        DEBUG_PRINT(F("-"));
                        DEBUG_PRINT(e->startTime + e->duration);
                        DEBUG_PRINTLN(F("ms)"));
                        lastOffEventLog = currentShowTime;
                    }
                }
                break;
            }
        }
    }
    if (!eventFound)
    {
        currentEffectType = CMD_OFF;
        currentEffectStart = currentShowTime;
        currentEffectDuration = 0;

        // Debug: log when we fall through to OFF (no matching event)
        static uint32_t lastNoEventLog = 0;
        if (currentShowTime - lastNoEventLog > 500) // Log every 500ms max
        {
            DEBUG_PRINT(F("[Schedule] t="));
            DEBUG_PRINT(currentShowTime);
            DEBUG_PRINTLN(F("ms -> NO MATCHING EVENT, setting OFF"));
            lastNoEventLog = currentShowTime;
        }
    }

#if DEBUG_MODE
    // Log only when the selected event changes (helps debug "gaps not turning off")
    static int16_t lastScheduledEventIndex = -2; // -2=uninitialized, -1=none/off, >=0=showSchedule index
    if (selectedIndex != lastScheduledEventIndex)
    {
        DEBUG_PRINT(F("[Schedule] t="));
        DEBUG_PRINT(currentShowTime);
        DEBUG_PRINT(F("ms prop="));
        DEBUG_PRINT(propID);
        DEBUG_PRINT(F(" -> "));

        if (selectedIndex < 0)
        {
            DEBUG_PRINTLN(F("OFF (no active event)"));
        }
        else
        {
            const ShowEvent *e = &showSchedule[selectedIndex];
            DEBUG_PRINT(F("event#"));
            DEBUG_PRINT(selectedIndex);
            DEBUG_PRINT(F(" start="));
            DEBUG_PRINT(e->startTime);
            DEBUG_PRINT(F(" dur="));
            DEBUG_PRINT(e->duration);
            DEBUG_PRINT(F(" end="));
            DEBUG_PRINT(e->startTime + e->duration);
            DEBUG_PRINT(F(" effect="));
            DEBUG_PRINTLN(e->effectType);
        }

        lastScheduledEventIndex = selectedIndex;
    }
#endif
}

// ====================== EFFECT RENDERERS =====================
// One NeoPixel buffer, one show() after all ranges. A renderer can clear
// its own range without erasing the pixels already drawn for another part.
struct PixelRange
{
    uint16_t offset, count;
    uint8_t brightness;
    uint32_t *out = nullptr; // Draws into a list instead of the strip
    uint32_t scale(uint32_t color) const
    {
        if (brightness == 100 || !color) return color;
        // Scale RGB and the optional white channel before the hardware cap.
        uint32_t result = 0;
        for (int shift = 0; shift <= 24; shift += 8)
            result |= ((((color >> shift) & 255u) * brightness + 50u) / 100u) << shift;
        return result;
    }
    uint16_t numPixels() const { return count; }
    void fill(uint32_t color) const
    {
        color = scale(color);
        if (!out) strip.fill(color, offset, count);
        else for (uint16_t i = 0; i < count; i++) out[i] = color;
    }
    void clear() const { fill(0); }
    void setPixelColor(uint16_t i, uint32_t color) const
    {
        if (i >= count) return;
        if (out) out[i] = scale(color);
        else strip.setPixelColor(offset + i, scale(color));
    }
};
PixelRange pixels;

void renderSolid(uint32_t color)
{
    pixels.fill(color);
    markDirty();
}

void renderCameraFlash(uint32_t localTime, uint32_t color)
{
    if (localTime % 500 < 50)
    {
        pixels.fill(makeColor(255, 255, 255));
    }
    else
    {
        pixels.clear();
    }
    markDirty();
}

void renderStrobe(uint32_t localTime, uint32_t color)
{
    if ((localTime / 33) % 2 == 0)
    {
        pixels.fill(color);
    }
    else
    {
        pixels.clear();
    }
    markDirty();
}

void renderRainbowChaseShow(uint32_t localTime)
{
    float speed = (currentEffectSpeed == 0) ? 1.0f : (float)currentEffectSpeed / 50.0f;
    float cycles = localTime * speed / 2000.0f;
    uint16_t hueOffset = (uint16_t)((cycles - floorf(cycles)) * 65536.0f);
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        int pixelHue = hueOffset + (i * 65536L / pixels.numPixels());
        pixels.setPixelColor(i, strip.gamma32(strip.ColorHSV(pixelHue)));
    }
    markDirty();
}

void renderRainbowHold()
{
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        int pixelHue = (i * 65536L / pixels.numPixels());
        pixels.setPixelColor(i, strip.gamma32(strip.ColorHSV(pixelHue)));
    }
    markDirty();
}

void renderWipe(uint32_t localTime, uint32_t color)
{
    float progress = (float)localTime / (float)currentEffectDuration;
    if (progress > 1.0)
        progress = 1.0;
    int litPixels = (int)(progress * pixels.numPixels());
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        bool lit = (currentEffectFlags & 0x01) ? (i >= pixels.numPixels() - litPixels)
                                               : (i < litPixels);
        pixels.setPixelColor(i, lit ? color : 0);
    }
    markDirty();
}

void renderChase(uint32_t localTime, uint32_t color)
{
    float speed = (currentEffectSpeed == 0) ? 2.0f : (float)currentEffectSpeed / 50.0f;
    float widthRatio = (currentEffectWidth == 0) ? 0.1f : (float)currentEffectWidth / 255.0f;

    float effectiveTime = (float)localTime / 1000.0f * speed;
    float posInCycle = effectiveTime - floor(effectiveTime);
    if (currentEffectFlags & 0x01) posInCycle = 1.0f - posInCycle;

    int center = posInCycle * pixels.numPixels();
    int width = max(1, (int)(pixels.numPixels() * widthRatio));

    pixels.clear();
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        // Wrap-around logic for smoother scrolling? Original code didn't wrap.
        // Original: if (abs(i - center) < width)
        if (abs(i - center) < width)
        {
            pixels.setPixelColor(i, color);
        }
    }
    markDirty();
}

void renderScanner(uint32_t localTime, uint32_t packedRGB)
{
    float speed = (currentEffectSpeed == 0) ? 2.0f : (float)currentEffectSpeed / 50.0f;
    float t = (float)localTime / 1000.0f * speed;
    float pos = (sin(t) + 1.0f) / 2.0f;
    int center = pos * (pixels.numPixels() - 1);

    float widthRatio = (currentEffectWidth == 0) ? 0.1f : (float)currentEffectWidth / 255.0f;
    // Scanner "width" acts as the decay distance (original was 5 pixels/units hardcoded)
    // Map 0.0-1.0 width to 1-20 pixels?
    float distLimit = max(2.0f, widthRatio * 50.0f);

    pixels.clear();
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        float dist = abs(i - center);
        if (dist < distLimit)
        {
            float dim = 1.0 - (dist / distLimit);
            pixels.setPixelColor(i, dimColor(packedRGB, dim));
        }
    }
    markDirty();
}

void renderMeteor(uint32_t localTime, uint32_t packedRGB)
{
    float speed = (currentEffectSpeed == 0) ? 2.0f : (float)currentEffectSpeed / 50.0f;
    float effectiveTime = (float)localTime / 1000.0f * speed;
    float t = effectiveTime - floor(effectiveTime);

    float widthRatio = (currentEffectWidth == 0) ? 0.33f : (float)currentEffectWidth / 255.0f;
    int tailLen = max(1, (int)(pixels.numPixels() * widthRatio));

    pixels.clear();
    if (currentEffectFlags & 0x01)
    {
        // Reversed: head travels right-to-left
        int head = (pixels.numPixels() - 1) - (int)(t * pixels.numPixels());
        for (int i = 0; i < pixels.numPixels(); i++)
        {
            if (i >= head && i < head + tailLen)
            {
                float decay = (float)(i - head) / (float)tailLen;
                pixels.setPixelColor(i, dimColor(packedRGB, 1.0 - decay));
            }
        }
    }
    else
    {
        // Normal: head travels left-to-right
        int head = t * pixels.numPixels();
        for (int i = 0; i < pixels.numPixels(); i++)
        {
            if (i <= head && i > head - tailLen)
            {
                float decay = (float)(head - i) / (float)tailLen;
                pixels.setPixelColor(i, dimColor(packedRGB, 1.0 - decay));
            }
        }
    }
    markDirty();
}

void renderBreathe(uint32_t localTime, uint32_t packedRGB)
{
    float speed = (currentEffectSpeed == 0) ? 2.0f : (float)currentEffectSpeed / 50.0f;
    float t = (float)localTime / 1000.0f * speed;
    float b = (sin(t * 3.14159) + 1.0f) / 2.0f;
    pixels.fill(dimColor(packedRGB, b));
    markDirty();
}

void renderHeartbeat(uint32_t localTime, uint32_t packedRGB)
{
    float t = (float)(localTime % 1000) / 1000.0f;
    float brightness = 0;
    if (t < 0.15)
    {
        brightness = sin(t * 3.14159 / 0.15);
    }
    else if (t > 0.25 && t < 0.45)
    {
        brightness = sin((t - 0.25) * 3.14159 / 0.2) * 0.6;
    }
    pixels.fill(dimColor(packedRGB, brightness));
    markDirty();
}

void renderSparkle(uint32_t localTime, uint32_t packedRGB)
{
    pixels.fill(dimColor(packedRGB, 0.2));
    srand(localTime / 50);
    uint32_t sparkleWhite = makeColor(255, 255, 255);
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        if ((rand() % 100) > 90)
        {
            pixels.setPixelColor(i, sparkleWhite);
        }
    }
    markDirty();
}

void renderFire(uint32_t localTime)
{
    srand(localTime / 80);
    // Pre-compute fire colors for RGBW compatibility
    uint32_t fireRed = makeColor(255, 0, 0);
    uint32_t fireYellow = makeColor(255, 255, 0);
    uint32_t fireOrange = makeColor(255, 80, 0);
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        int r = rand() % 100;
        uint32_t c = fireRed;
        if (r > 80)
        {
            c = fireYellow;
        }
        else if (r > 50)
        {
            c = fireOrange;
        }
        pixels.setPixelColor(i, c);
    }
    markDirty();
}

void renderEnergy(uint32_t localTime, uint32_t color, uint32_t color2)
{
    float t = (float)localTime / 500.0f;
    // Note: color/color2 are already RGBW-converted, extract original RGB from event data
    uint8_t r1 = (currentEffectColor >> 16) & 0xFF, g1 = (currentEffectColor >> 8) & 0xFF, b1 = currentEffectColor & 0xFF;
    uint8_t r2 = (currentEffectColor2 >> 16) & 0xFF, g2 = (currentEffectColor2 >> 8) & 0xFF, b2 = currentEffectColor2 & 0xFF;
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        float w1 = sin(i * 0.2 + t);
        float w2 = sin(i * 0.3 - t * 1.5);
        float val = (w1 + w2 + 2.0f) / 4.0f;
        uint8_t r = r1 + (r2 - r1) * val;
        uint8_t g = g1 + (g2 - g1) * val;
        uint8_t b = b1 + (b2 - b1) * val;
        pixels.setPixelColor(i, makeColor(r, g, b));
    }
    markDirty();
}

void renderGlitch(uint32_t localTime, uint32_t color, uint32_t color2)
{
    srand(localTime / 50);
    if (rand() % 10 > 7)
    {
        pixels.fill(color2);
    }
    else
    {
        pixels.fill(color);
    }
    markDirty();
}

void renderAlternate(uint32_t color, uint32_t color2)
{
    for (int i = 0; i < pixels.numPixels(); i++)
    {
        pixels.setPixelColor(i, (i % 2 == 0) ? color : color2);
    }
    markDirty();
}

void renderFrame()
{
    // Debug: log current effect type periodically
    static uint32_t lastRenderLog = 0;
    static uint8_t lastLoggedEffect = 0xFF;
    if (currentEffectType != lastLoggedEffect || (millis() - lastRenderLog > 1000))
    {
        DEBUG_PRINT(F("[renderFrame] t="));
        DEBUG_PRINT(currentShowTime);
        DEBUG_PRINT(F("ms effect="));
        DEBUG_PRINT(currentEffectType);
        DEBUG_PRINT(F(" lastRendered="));
        DEBUG_PRINT(lastRenderedEffectType);
        DEBUG_PRINT(F(" stripIsOff="));
        DEBUG_PRINTLN(stripIsOff ? F("true") : F("false"));
        lastRenderLog = millis();
        lastLoggedEffect = currentEffectType;
    }

    // Safety: force OFF if we've run past the selected effect's end time.
    // This makes gaps reliably clear even if scheduling hiccups.
    if (currentEffectType != CMD_OFF && currentEffectDuration > 0)
    {
        const uint32_t endTime = currentEffectStart + currentEffectDuration;
        if (currentShowTime >= endTime)
        {
            currentEffectType = CMD_OFF;
            currentEffectStart = currentShowTime;
            currentEffectDuration = 0;
        }
    }

    // Robust OFF handling: ALWAYS clear and show when in OFF state.
    // This ensures LEDs turn off reliably even if previous clear failed.
    if (currentEffectType == CMD_OFF)
    {
        strip.clear();
        strip.show();

        if (lastRenderedEffectType != CMD_OFF)
        {
            DEBUG_PRINT(F("[renderFrame] OFF transition from effect "));
            DEBUG_PRINTLN(lastRenderedEffectType);
        }

        stripIsOff = true;
        frameDirty = false;
        lastRenderedEffectType = CMD_OFF;
        return;
    }

    // The scheduler selected the highest priority group. Subsequent groups,
    // even those with the same start and duration, remain hidden.
    for (int i = scheduledIndex; i >= 0 && i < showLength; i++)
    {
        const ShowEvent &e = showSchedule[i];
        if (i != scheduledIndex && !e.offset) break;
        selectEffect(e);
        pixels = { e.offset, e.count ? e.count : numLeds, 100 };
        if (animations.size[i])
        {
            const float at = 100.0f * (currentShowTime - e.startTime) / e.duration;
            selectKeys(animations.keys + animations.start[i], animations.size[i], at);
        }
        renderRange();
        if (!e.count || e.offset + e.count == numLeds) break;
    }
}

// Applies keyframes to the selected effect at a percentage of its duration.
void selectKeys(const LightKey *keys, uint8_t count, float at)
{
    const auto sample = sampleKeys(keys, count, at);
    currentEffectColor = sample.rgb;
    currentEffectSpeed = sample.speed;
    currentEffectWidth = sample.width;
    pixels.brightness = sample.brightness;
}

// The V7 player asks for a V5 effect as a list of RGB colors. White is separated
// afterwards, once layers and blends are finished.
void drawNative(const layered::Look &look, const LightKey *keys, uint32_t localMs, uint32_t durationMs,
                uint16_t count, uint32_t *out)
{
    const bool rgbw = isRGBW;
    isRGBW = false;
    currentEffectType = look.effect;
    currentEffectStart = currentShowTime - localMs;
    currentEffectDuration = durationMs;
    currentEffectColor = look.color;
    currentEffectColor2 = look.color2;
    currentEffectSpeed = look.speed;
    currentEffectWidth = look.width;
    currentEffectFlags = look.flags;
    pixels = {0, count, 100, out};
    // A blend can keep a look moving after its end. Its last key stays.
    if (look.keys) selectKeys(keys, look.keys, min(100.0f, 100.0f * localMs / durationMs));
    renderRange();
    isRGBW = rgbw;
}

void renderLayered()
{
    const uint32_t *colors = layers.draw(currentShowTime, drawNative);
    if (!colors)
    {
        strip.clear();
        strip.show();
        stripIsOff = true;
        frameDirty = false;
        lastRenderedEffectType = CMD_OFF;
        return;
    }
    for (uint16_t i = 0; i < numLeds; i++)
        strip.setPixelColor(i, makeColorFromPacked(colors[i]));
    lastActiveAnimationTime = millis();
    lastRenderedEffectType = CMD_SOLID_COLOR;
    markDirty();
}

void drawShow()
{
    if (layeredShow)
    {
        renderLayered();
        return;
    }
    checkSchedule();
    renderFrame();
}

void renderRange()
{
    uint32_t localTime = currentShowTime - currentEffectStart;
    // Convert packed RGB to strip color (handles RGBW conversion if needed)
    uint32_t c = makeColorFromPacked(currentEffectColor);
    uint32_t c2 = makeColorFromPacked(currentEffectColor2);

    switch (currentEffectType)
    {
    case CMD_SOLID_COLOR:
        renderSolid(c);
        break;
    case CMD_CAMERA_FLASH:
        renderCameraFlash(localTime, c);
        break;
    case CMD_STROBE:
        renderStrobe(localTime, c);
        break;
    case CMD_RAINBOW_CHASE:
        renderRainbowChaseShow(localTime);
        break;
    case CMD_RAINBOW_HOLD:
        renderRainbowHold();
        break;
    case CMD_WIPE:
        renderWipe(localTime, c);
        break;
    case CMD_CHASE:
        renderChase(localTime, c);
        break;
    case CMD_SCANNER:
        renderScanner(localTime, currentEffectColor);
        break;
    case CMD_METEOR:
        renderMeteor(localTime, currentEffectColor);
        break;
    case CMD_BREATHE:
        renderBreathe(localTime, currentEffectColor);
        break;
    case CMD_HEARTBEAT:
        renderHeartbeat(localTime, currentEffectColor);
        break;
    case CMD_SPARKLE:
        renderSparkle(localTime, currentEffectColor);
        break;
    case CMD_FIRE:
        renderFire(localTime);
        break;
    case CMD_ENERGY:
        renderEnergy(localTime, c, c2);
        break;
    case CMD_GLITCH:
        renderGlitch(localTime, c, c2);
        break;
    case CMD_ALTERNATE:
        renderAlternate(c, c2);
        break;
    default:
        if (!stripIsOff)
        {
            strip.clear();
            markAllOff();
        }
        break;
    }

    lastRenderedEffectType = currentEffectType;
}

// ====================== SETUP ================================
void setup()
{
    // Check button FIRST before any delays - critical for USB mode entry
    pinMode(CONFIG_BUTTON_PIN, INPUT_PULLUP);
    delay(50); // Brief debounce
    bool enterUSBMode = shouldEnterUSBModeOnBoot();

    Serial.begin(115200);

#if DEBUG_MODE
    // Only wait for serial if NOT entering USB mode (don't delay USB mode entry)
    if (!enterUSBMode)
    {
        // Wait for USB serial to enumerate (critical for Pico USB CDC)
        // Timeout after 3 seconds to avoid blocking if no serial monitor attached
        unsigned long serialWaitStart = millis();
        while (!Serial && (millis() - serialWaitStart < 3000))
        {
            delay(10);
        }
        delay(100); // Extra settling time
    }

    Serial.println();
    Serial.println(F("========================================"));
    Serial.println(F("  PicoLume Receiver v0.4.0 (V5, V7)"));
    Serial.println(F("========================================"));
#endif

    EEPROM.begin(256);

    Wire.setSDA(OLED_SDA_PIN);
    Wire.setSCL(OLED_SCL_PIN);
    Wire.begin();
    if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C))
    {
        Serial.println(F("SSD1306 fail"));
    }
    display.setRotation(2);
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.print(F("Booting..."));
    display.display();

    strip.begin();
    strip.setBrightness(DEFAULT_BRIGHTNESS);
    strip.clear();
    markAllOff();
    showIfDirty();

    propID = loadPropID();
    DEBUG_PRINT(F("Prop ID from EEPROM: "));
    DEBUG_PRINTLN(propID);

    if (enterUSBMode)
    {
        runUSBMode();
    }

    showLoaded = loadShowFromFlashWithRetry(4);
    lastShowLoadAttemptTime = millis();

    if (!showLoaded)
    {
        display.clearDisplay();
        display.setCursor(0, 0);
        display.println(F("NO SHOW FILE!"));
        display.println(F(""));
        display.println(F("Hold BTN + power"));
        display.println(F("to upload show.bin"));
        display.display();
        strip.setPixelColor(0, strip.Color(50, 0, 0));
        strip.show();
        delay(2000);
    }

    applyStripConfiguration();

    showBootStatus(F("Starting radio..."));

    attachInterrupt(digitalPinToInterrupt(CONFIG_BUTTON_PIN), button_isr, FALLING);

    radioInitialized = initializeRadioWithRetry(3);
    lastRadioInitAttemptTime = millis();

    lastLocalMillis = millis();
    updateDisplay();

#if DEBUG_MODE
    Serial.println(F("========================================"));
    Serial.println(F("  SETUP COMPLETE - READY"));
    Serial.println(F("========================================"));
    Serial.print(F("Prop ID: "));
    Serial.println(propID);
    Serial.print(F("Show Events: "));
    Serial.println(showLength);
    Serial.print(F("Radio: "));
    Serial.println(radioInitialized ? F("OK") : F("FAILED"));
    Serial.println(F("========================================"));
    Serial.println();
#endif
}

// ====================== MAIN LOOP ============================
void loop()
{
    unsigned long now = millis();
    unsigned long delta = now - lastLocalMillis;
    lastLocalMillis = now;

    bool buttonIsDown = (digitalRead(CONFIG_BUTTON_PIN) == LOW);
    if (buttonIsDown && !buttonWasDown)
    {
        buttonDownTime = now;
        longPressHandled = false;
    }

    if (buttonIsDown && !longPressHandled && (now - buttonDownTime > LONG_PRESS_MS))
    {
        longPressHandled = true;
        detachInterrupt(digitalPinToInterrupt(CONFIG_BUTTON_PIN));
        handleSetupMode();
    }
    buttonWasDown = buttonIsDown;

    recoverShowIfNeeded(now);
    recoverRadioIfNeeded(now);

    if (!radioInitialized)
    {
        if (now - lastDisplayUpdateTime > 250)
        {
            display.clearDisplay();
            display.setTextSize(1);
            display.setTextColor(SSD1306_WHITE);
            display.setCursor(0, 0);
            display.print(F("Radio offline"));
            display.setCursor(0, 12);
            display.print(F("Retrying boot..."));
            display.display();
            lastDisplayUpdateTime = now;
        }
        return;
    }

    // Reset per-frame state
    packetReceivedThisFrame = false;

    if (driver.available())
    {
        uint8_t buf[sizeof(RadioPacket)];
        uint8_t len = sizeof(buf);
        if (driver.recv(buf, &len))
        {
            lastPacketTime = now;
            lastRSSI = driver.lastRssi();
            RadioPacket packet;
            memcpy(&packet, buf, sizeof(packet));
            currentShowTime = packet.masterTime;
            isShowPlaying = (packet.state == 1);
            packetReceivedThisFrame = true; // Don't also increment by delta
        }
    }

    if (buttonPressFlag && !buttonIsDown)
    {
        inTestMode = !inTestMode;
        if (!inTestMode)
        {
            strip.clear();
            markAllOff();
            showIfDirty();
        }
        animationStep = 0;
        buttonPressFlag = false;
    }

    if (inTestMode)
    {
        animationRainbowChase();
    }
    else if (isShowPlaying)
    {
        // Only run show when playing
        // Only increment time locally if we didn't receive a packet this frame
        // (packet.masterTime is authoritative; adding delta would double-advance time)
        if (!packetReceivedThisFrame)
        {
            currentShowTime += delta;
        }

        // Check if we're past the end of all events for this prop
        if (showEndTime > 0 && currentShowTime > showEndTime)
        {
            // Show complete - turn off LEDs once
            if (!stripIsOff)
            {
                DEBUG_PRINTLN(F("Show ended - turning off LEDs"));
                strip.clear();
                strip.show();
                stripIsOff = true;
                frameDirty = false;
                lastRenderedEffectType = CMD_OFF;
            }
        }
        else
        {
            const uint32_t began = micros();
            drawShow();
            noteFrame(began);
        }
    }
    else
    {
        // Standby: keep LEDs off until show starts
        if (!stripIsOff)
        {
            strip.clear();
            strip.show();
            stripIsOff = true;
            frameDirty = false;
            lastRenderedEffectType = CMD_OFF;
        }
    }
    showIfDirty();

    if (now - lastDisplayUpdateTime > 250)
    {
        updateDisplay();
        lastDisplayUpdateTime = now;
    }
}
