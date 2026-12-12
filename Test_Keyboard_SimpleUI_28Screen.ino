/**
 * TEST RIGHT NOW (No E-Ink Needed Yet!): Black ES3C28P Built-in 2.8" IPS Screen
 * Lets you test your Bluetooth keyboard & preview SimpleUI + KOReader Margins TODAY!
 *
 * ARDUINO IDE INSTALL (Library Manager):
 *  1. Adafruit ILI9341  (clicks "Install All" to get Adafruit GFX too)
 *  2. NimBLE-Arduino    (install latest v2.x)
 *
 * ARDUINO IDE TOOLS MENU:
 *  - Board: "ESP32S3 Dev Module" | USB CDC On Boot: "Disabled" | PSRAM: "OPI PSRAM"
 *
 * KEYBOARD CONTROLS (Switch keyboard to Bluetooth pairing mode!):
 *  - Up / Down / Left / Right / Space : Move / Flip Pages
 *  - Enter                            : Open Book in KOReader View
 *  - M                                : Cycle Page Margins (12px / 20px / 28px)
 *  - L or Esc                         : Back to SimpleUI Library
 */

#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <NimBLEDevice.h>

// --- Black ES3C28P Built-In 2.8" IPS Pins (ILI9341V) ---
#define TFT_SCK   12
#define TFT_MISO  13
#define TFT_MOSI  11
#define TFT_CS    10
#define TFT_DC    46
#define TFT_RST   -1
#define TFT_BL    45

// E-Ink Paper & Ink Palette on the 2.8" IPS Screen
#define PAPER_BG  0xEF7D  // Warm E-ink cream (#EBEAE2)
#define INK_BLACK 0x18E3  // Deep charcoal ink (#18181B)
#define INK_GRAY  0x7BEF
#define OK_GREEN  0x04A3

SPIClass tftSPI(FSPI);
Adafruit_ILI9341 tft = Adafruit_ILI9341(&tftSPI, TFT_DC, TFT_CS, TFT_RST);

static NimBLEUUID hidServiceUuid("1812");
static NimBLEUUID reportCharUuid("2a4d");
static const NimBLEAdvertisedDevice* targetBleDev = nullptr;
static bool doBleConnect = false;
static bool bleConnected = false;
String bleName = "Scanning BT...";
String lastKeyLabel = "None";

int viewMode = 0;     // 0 = SimpleUI Library, 1 = KOReader Book Page
int marginPx = 20;    // Cycles 12 -> 20 -> 28 px
int selIdx = 0;
int pageNum = 1;
volatile int pendingCmd = 0;
volatile uint8_t lastRawHid = 0;

const char* sampleTitles[3] = {
  "The Time Machine (.epub)",
  "Meditations Book IV (.epub)",
  "Pocket Reader Notes (.txt)"
};

const char* sampleText =
  "  The Time Traveller was expounding a recondite matter to us. "
  "His grey eyes shone and twinkled, and his usually pale face was flushed.\n\n"
  "  'You must follow me carefully. I shall have to controvert one or two "
  "ideas that are almost universally accepted.'";

void notifyCallback(NimBLERemoteCharacteristic*, uint8_t* pData, size_t length, bool) {
  if (length < 2) return;
  uint8_t key = (length >= 8) ? pData[2] : pData[0];
  if (key == 0) return;

  lastRawHid = key;
  Serial.printf("BLE Key HID: 0x%02X\n", key);

  if (key == 0x4F || key == 0x51 || key == 0x2C || key == 0x4E) pendingCmd = 1;      // Next/Down/Space
  else if (key == 0x50 || key == 0x52 || key == 0x4B || key == 0x2A) pendingCmd = 2; // Prev/Up
  else if (key == 0x28) pendingCmd = 3; // Enter
  else if (key == 0x10) pendingCmd = 4; // 'M' -> Margins
  else if (key == 0x0F || key == 0x29) pendingCmd = 5; // 'L' / Esc -> Library
  else pendingCmd = 9;
}

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    if (dev->haveServiceUUID() && dev->isAdvertisingService(hidServiceUuid)) {
      targetBleDev = dev;
      bleName = dev->getName().length() ? String(dev->getName().c_str()) : "BLE Keyboard";
      doBleConnect = true;
      NimBLEDevice::getScan()->stop();
    }
  }
};

void connectKeyboard() {
  NimBLEClient* client = NimBLEDevice::createClient();
  if (!client->connect(targetBleDev)) {
    NimBLEDevice::deleteClient(client);
    NimBLEDevice::getScan()->start(0);
    return;
  }
  NimBLERemoteService* svc = client->getService(hidServiceUuid);
  if (!svc) { client->disconnect(); return; }
  const auto& chars = svc->getCharacteristics(true);
  for (auto* c : chars) {
    if (c->getUUID().equals(reportCharUuid) && c->canNotify()) {
      c->subscribe(true, notifyCallback, true);
      bleConnected = true;
    }
  }
}

void drawUI() {
  tft.fillScreen(PAPER_BG);

  // Live Keyboard Test Status Strip at Top
  tft.fillRect(0, 0, 240, 26, bleConnected ? OK_GREEN : INK_BLACK);
  tft.setTextColor(0xFFFF);
  tft.setTextSize(1);
  tft.setCursor(8, 9);
  if (bleConnected) {
    tft.printf("BLE OK: %s | Key: %s", bleName.substring(0, 11).c_str(), lastKeyLabel.c_str());
  } else {
    tft.print("BLE Scanning... Put KB in BT Mode");
  }

  if (viewMode == 0) {
    // SimpleUI Library Preview
    tft.setTextColor(INK_BLACK);
    tft.setCursor(14, 38);
    tft.print("SimpleUI   3 Books   Margin: ");
    tft.printf("%dpx", marginPx);
    tft.drawFastHLine(12, 52, 216, INK_BLACK);

    for (int i = 0; i < 3; i++) {
      int y = 64 + i * 54;
      bool sel = (i == selIdx);
      if (sel) tft.fillRoundRect(12, y, 216, 44, 5, INK_BLACK);
      else tft.drawRoundRect(12, y, 216, 44, 5, INK_BLACK);
      tft.setTextColor(sel ? PAPER_BG : INK_BLACK);
      tft.setCursor(20, y + 12);
      tft.print(sampleTitles[i]);
      tft.setCursor(20, y + 26);
      tft.print(i == 0 ? "Ch 1 · 18% read" : "Unread · Ready");
    }

    tft.setTextColor(INK_BLACK);
    tft.drawFastHLine(12, 286, 216, INK_BLACK);
    tft.setCursor(12, 296);
    tft.print("Arrows:Move  Enter:Open  M:Margin");
  } else {
    // KOReader Reading View with Real Adjustable Margins
    tft.drawRect(marginPx, 34, 240 - marginPx * 2, 252, 0xCE79); // Faint margin guide
    tft.setTextColor(INK_BLACK);
    tft.setTextSize(1);
    int x = marginPx + 4;
    int y = 44;
    int maxX = 240 - marginPx - 6;

    const char* p = sampleText;
    while (*p && y < 274) {
      if (*p == '\n') { x = marginPx + 4; y += 13; p++; continue; }
      String word = "";
      while (*p && *p != ' ' && *p != '\n') word += *p++;
      if (x + (int)word.length() * 6 > maxX) { x = marginPx + 4; y += 13; }
      tft.setCursor(x, y);
      tft.print(word);
      x += word.length() * 6 + 6;
      if (*p == ' ') p++;
    }

    // KOReader Bottom Status Bar
    tft.drawFastHLine(marginPx, 290, 240 - marginPx * 2, INK_BLACK);
    tft.setCursor(marginPx, 298);
    tft.printf("Ch 1/12 · Pg %d · Margin %dpx · L:Lib", pageNum, marginPx);
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  tftSPI.begin(TFT_SCK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.begin();
  tft.setRotation(0); // Portrait 240x320

  NimBLEDevice::init("ES3C28P-Test");
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(new ScanCallbacks());
  scan->setActiveScan(true);
  scan->start(0);

  drawUI();
}

void loop() {
  if (doBleConnect) {
    doBleConnect = false;
    connectKeyboard();
    drawUI();
  }

  if (pendingCmd != 0) {
    int cmd = pendingCmd;
    pendingCmd = 0;
    if (cmd == 1) {
      lastKeyLabel = "NEXT";
      if (viewMode == 0) selIdx = (selIdx + 1) % 3;
      else pageNum++;
    } else if (cmd == 2) {
      lastKeyLabel = "PREV";
      if (viewMode == 0) selIdx = (selIdx + 2) % 3;
      else if (pageNum > 1) pageNum--;
    } else if (cmd == 3) {
      lastKeyLabel = "ENTER";
      viewMode = 1;
    } else if (cmd == 4) {
      lastKeyLabel = "MARGIN";
      marginPx = (marginPx == 12) ? 20 : (marginPx == 20 ? 28 : 12);
    } else if (cmd == 5) {
      lastKeyLabel = "LIB";
      viewMode = 0;
    } else {
      lastKeyLabel = String("0x") + String(lastRawHid, HEX);
    }
    drawUI();
  }
  delay(20);
}