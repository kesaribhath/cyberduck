/**
 * FINALIZED E-INK + 4-BUTTON OS: SimpleUI + KOReader Edition
 * Target Board  : Black ES3C28P (ESP32-S3) + 4.2" E-Ink (GDEY042T81) + 4-Button Strip
 * Features      : .EPUB & .TXT reader (SimpleUI shelf + KOReader crisp margins 12/20/28px)
 * Inputs        : 4-Button Analog Strip (IO2) + Bluetooth BLE Keyboard (NimBLE v2.x) + BOOT (IO0)
 *
 * FINALISED WIRING (Zero Soldering on ES3C28P · Uses Only IO & I2C Plugs):
 *  - 4-Button Strip    : AD/OUT=IO2 (ADC1), VCC=3.3V, GND=GND
 *  - E-Ink Driver V1.5 : CS1=IO16, DC=IO21, SCK=IO14, SDA=IO3, 3V3=3.3V, GND=GND
 *  - SD_MMC (Built-in) : CLK=38, CMD=40, D0=39 (exact ES3C28P SDIO pins)
 */

#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <FS.h>
#include <SD_MMC.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <driver/gpio.h>
#include <GxEPD2_BW.h>
#include <Fonts/FreeSerif9pt7b.h>
#include <Fonts/FreeSerif12pt7b.h>
#include <NimBLEDevice.h>
#include <unzipLIB.h>
#include <vector>

// --- Unused ES3C28P Peripherals Shut Off for Battery Life ---
#define CYD_BL_PIN     45
#define CYD_AUDIO_EN    1
#define CYD_TFT_CS     10
#define CYD_TFT_MOSI   11
#define CYD_TFT_SCK    12
#define CYD_TFT_DC     46
#define BAT_ADC_PIN     9   // 2:1 resistor divider on ES3C28P
#define WAKE_BOOT_PIN   0   // Built-in BOOT tactile button on ES3C28P left edge

// --- 4-Button Analog Resistor Ladder (1 wire on IO2 = ADC1_CH1) ---
#define BTN_ADC_PIN     2   // K1(Prev), K2(Select/Menu), K3(Next), K4(Shelf/Margins)

// --- Exact ES3C28P SDIO MicroSD Pins (CLK=38, CMD=40, D0=39) ---
#define SD_CLK_PIN     38
#define SD_CMD_PIN     40
#define SD_D0_PIN      39

// --- Black Driver V1.5 Pins (Switch = 0.47 Ohm) ---
#define EPD_CS         16   // From I2C socket IO16
#define EPD_DC         21   // From IO socket IO21
#define EPD_SCK        14   // From IO socket IO14
#define EPD_SDA         3   // From IO socket IO3
#define EPD_RST        -1
#define EPD_BUSY       -1
#define AUTO_SLEEP_MS 300000UL

SPIClass epdSPI(HSPI);
GxEPD2_BW<GxEPD2_420_GDEY042T81, GxEPD2_420_GDEY042T81::HEIGHT> epd(
  GxEPD2_420_GDEY042T81(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY)
);

Preferences prefs;
UNZIP epubZip;
File zipRawFile;
bool sdMounted = false;
bool btnLadderReady = false;
bool btnIdleHigh = true; // Auto-detected in setup() for both pull-up & pull-down 4-key modules

// --- Book Catalog State ---
enum ItemType { ITEM_TXT, ITEM_EPUB };
struct BookEntry {
  String path;
  String title;
  ItemType type;
};
std::vector<BookEntry> library;
int selectedBookIdx = 0;

enum UiScreen { SCREEN_LIBRARY, SCREEN_READER, SCREEN_QUICKMENU };
UiScreen uiScreen = SCREEN_LIBRARY;
int quickMenuIdx = 0;

// KOReader Style Settings (Saved in NVS)
const int MARGIN_X_OPTS[3]   = { 12, 20, 28 };
const int MARGIN_TOP_OPTS[3] = { 16, 22, 28 };
int marginLevel = 1; // 0=Compact(12px), 1=KOReader(20px), 2=Wide(28px)
int fontLevel   = 0; // 0=9pt Serif (crisp), 1=12pt Serif (large)

// Active Book Text & Pagination
std::vector<String> epubChapters;
String epubBaseDir = "";
String activeBookTitle = "";
int currentChapter = 0;
String chapterBuffer = "";
std::vector<size_t> pageStarts;
size_t currentPageIdx = 0;
size_t nextOffset = 0;
int partialCount = 0;
unsigned long lastActivityMs = 0;

// --- NimBLE v2.x Keyboard State ---
static NimBLEUUID hidServiceUuid("1812");
static NimBLEUUID reportCharUuid("2a4d");
static const NimBLEAdvertisedDevice* targetBleDev = nullptr;
static bool doBleConnect = false;
static bool bleConnected = false;
volatile int pendingAction = 0; // 1=Next, 2=Prev, 3=Open/Menu, 4=Library, 5=Margin, 6=Clear, 9=Sleep

// --- unzipLIB Callbacks for SD_MMC ---
void* zipOpenCB(const char* fname, int32_t* pSize) {
  zipRawFile = SD_MMC.open(fname, FILE_READ);
  if (!zipRawFile) return nullptr;
  *pSize = (int32_t)zipRawFile.size();
  return (void*)&zipRawFile;
}
void zipCloseCB(void* p) {
  ZIPFILE* pzf = (ZIPFILE*)p;
  File* f = pzf ? (File*)pzf->fHandle : nullptr;
  if (f && *f) f->close();
}
int32_t zipReadCB(void* p, uint8_t* buf, int32_t len) {
  ZIPFILE* pzf = (ZIPFILE*)p;
  File* f = pzf ? (File*)pzf->fHandle : nullptr;
  return (f && *f) ? (int32_t)f->read(buf, len) : 0;
}
int32_t zipSeekCB(void* p, int32_t pos, int mode) {
  ZIPFILE* pzf = (ZIPFILE*)p;
  File* f = pzf ? (File*)pzf->fHandle : nullptr;
  if (!f || !*f) return 0;
  if (mode == SEEK_SET) f->seek(pos);
  else if (mode == SEEK_CUR) f->seek(f->position() + pos);
  else if (mode == SEEK_END) f->seek((int32_t)f->size() + pos);
  return (int32_t)f->position();
}

int readBatteryPct() {
  uint32_t mv = analogReadMilliVolts(BAT_ADC_PIN) * 2;
  if (mv < 3200) return 0;
  if (mv > 4180) return 100;
  return (int)((mv - 3200) * 100 / 980);
}

void shutdownES3C28PPeripherals() {
  pinMode(CYD_BL_PIN, OUTPUT);   digitalWrite(CYD_BL_PIN, LOW);
  pinMode(CYD_AUDIO_EN, OUTPUT); digitalWrite(CYD_AUDIO_EN, HIGH);

  SPIClass lcdSPI(FSPI);
  lcdSPI.begin(CYD_TFT_SCK, -1, CYD_TFT_MOSI, CYD_TFT_CS);
  pinMode(CYD_TFT_CS, OUTPUT);
  lcdSPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
  digitalWrite(CYD_TFT_CS, LOW); lcdSPI.transfer(0x28); delay(5); lcdSPI.transfer(0x10);
  digitalWrite(CYD_TFT_CS, HIGH);
  lcdSPI.endTransaction();
  lcdSPI.end();

  gpio_hold_en(GPIO_NUM_45);
  gpio_hold_en(GPIO_NUM_1);
  gpio_deep_sleep_hold_en();
}

// --- 4-Button Analog Ladder Reader (Auto-senses Pull-Up vs Pull-Down on IO2) ---
void init4ButtonLadder() {
  pinMode(BTN_ADC_PIN, INPUT);
  uint32_t lo = 3300, hi = 0;
  for (int i = 0; i < 6; i++) {
    uint32_t mv = analogReadMilliVolts(BTN_ADC_PIN);
    if (mv < lo) lo = mv;
    if (mv > hi) hi = mv;
    delay(4);
  }
  if ((hi - lo) < 60 && (hi > 2750 || lo < 420)) {
    btnLadderReady = true;
    btnIdleHigh = (hi > 2750);
  }
}

int decode4KeyStep(uint32_t mv) {
  if (btnIdleHigh) {
    if (mv < 380)  return 1; // K1 (▲ Prev)
    if (mv < 1100) return 2; // K2 (● Select / Menu)
    if (mv < 1900) return 3; // K3 (▼ Next)
    if (mv < 2680) return 4; // K4 (⌨ Shelf / Hold=Margins)
  } else {
    if (mv > 2750) return 1; // K1 (▲ Prev)
    if (mv > 1950) return 2; // K2 (● Select / Menu)
    if (mv > 1150) return 3; // K3 (▼ Next)
    if (mv > 450)  return 4; // K4 (⌨ Shelf / Hold=Margins)
  }
  return 0;
}

int read4Buttons() {
  if (!btnLadderReady) return 0;
  uint32_t a = analogReadMilliVolts(BTN_ADC_PIN);
  int k1 = decode4KeyStep(a);
  if (k1 == 0) return 0;
  delay(18);
  uint32_t b = analogReadMilliVolts(BTN_ADC_PIN);
  if (abs((int)a - (int)b) > 75 || decode4KeyStep(b) != k1) return 0;

  unsigned long t0 = millis();
  while (decode4KeyStep(analogReadMilliVolts(BTN_ADC_PIN)) == k1 && millis() - t0 < 800) {
    delay(15);
  }
  bool longPress = (millis() - t0 >= 680);
  if (k1 == 1) return 2; // Prev
  if (k1 == 2) return longPress ? 6 : 3; // Select / Menu (Hold = Full Clear)
  if (k1 == 3) return 1; // Next
  return longPress ? 5 : 4; // Shelf / Back (Hold = Cycle Margins)
}

int readBuiltInBootButton() {
  if (digitalRead(WAKE_BOOT_PIN) == HIGH) return 0;
  unsigned long t0 = millis();
  while (digitalRead(WAKE_BOOT_PIN) == LOW && millis() - t0 < 1500) delay(15);
  return (millis() - t0 >= 1200) ? 9 : 6; // Hold 1.2s = Sleep; Tap = Full Refresh
}

// --- NimBLE v2.x Keyboard Callbacks ---
void bleNotifyCB(NimBLERemoteCharacteristic*, uint8_t* pData, size_t length, bool) {
  if (length < 2) return;
  uint8_t key = (length >= 8) ? pData[2] : pData[0];
  if (key == 0) return;

  if (key == 0x4F || key == 0x51 || key == 0x2C || key == 0x4E) pendingAction = 1; // Right/Down/Space/PgDn
  else if (key == 0x50 || key == 0x52 || key == 0x4B || key == 0x2A) pendingAction = 2; // Left/Up/PgUp/Bksp
  else if (key == 0x28) pendingAction = 3;               // Enter (Open / Menu)
  else if (key == 0x0F || key == 0x29) pendingAction = 4; // 'L' or Esc (SimpleUI Library)
  else if (key == 0x10 || key == 0x09) pendingAction = 5; // 'M' or 'F' (Margins)
  else if (key == 0x15) pendingAction = 6;               // 'R' (Full Clear Refresh)
}

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    if (dev->haveServiceUUID() && dev->isAdvertisingService(hidServiceUuid)) {
      targetBleDev = dev;
      doBleConnect = true;
      NimBLEDevice::getScan()->stop();
    }
  }
};

void connectBleKeyboard() {
  if (!targetBleDev) return;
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
      c->subscribe(true, bleNotifyCB, true);
      bleConnected = true;
    }
  }
}

// --- EPUB XHTML Clean Formatter (KOReader Clarity) ---
String readZipEntryString(const char* entryName) {
  if (epubZip.locateFile(entryName) != UNZ_OK) return "";
  unz_file_info fi;
  epubZip.getFileInfo(&fi, NULL, 0, NULL, 0, NULL, 0);
  if (fi.uncompressed_size == 0 || fi.uncompressed_size > 450000) return "";
  char* buf = (char*)ps_malloc(fi.uncompressed_size + 1);
  if (!buf) buf = (char*)malloc(fi.uncompressed_size + 1);
  if (!buf) return "";
  epubZip.openCurrentFile();
  int n = epubZip.readCurrentFile((uint8_t*)buf, fi.uncompressed_size);
  epubZip.closeCurrentFile();
  buf[max(0, n)] = '\0';
  String res(buf);
  free(buf);
  return res;
}

String cleanXhtmlToBookText(const String& html) {
  String out;
  out.reserve(html.length() / 2);
  bool inTag = false, skipBlock = false, needIndent = false;
  String tag;

  for (size_t i = 0; i < html.length(); i++) {
    char c = html[i];
    if (c == '<') {
      inTag = true;
      tag = "";
      continue;
    }
    if (inTag) {
      if (c == '>') {
        inTag = false;
        tag.toLowerCase();
        if (tag.startsWith("head") || tag.startsWith("style") || tag.startsWith("script")) skipBlock = true;
        else if (tag.startsWith("/head") || tag.startsWith("/style") || tag.startsWith("/script")) skipBlock = false;
        else if (tag == "p" || tag.startsWith("p ") || tag == "div" || tag.startsWith("div ") || tag.startsWith("h1") || tag.startsWith("h2") || tag.startsWith("h3")) {
          if (out.length() > 0 && !out.endsWith("\n")) out += "\n";
          if (tag.startsWith("h")) out += "\n";
          else needIndent = true;
        } else if (tag == "br" || tag == "br/") {
          out += "\n";
        } else if (tag == "/h1" || tag == "/h2" || tag == "/h3") {
          out += "\n\n";
        }
      } else if (tag.length() < 24) {
        tag += c;
      }
      continue;
    }
    if (skipBlock) continue;
    if (c == '&') {
      int semi = html.indexOf(';', i);
      if (semi > (int)i && semi - (int)i <= 8) {
        String ent = html.substring(i + 1, semi);
        i = semi;
        if (needIndent) { out += "  "; needIndent = false; }
        if (ent == "ldquo" || ent == "rdquo" || ent == "quot") out += '"';
        else if (ent == "lsquo" || ent == "rsquo" || ent == "#39") out += "'";
        else if (ent == "mdash" || ent == "ndash") out += "-";
        else if (ent == "hellip") out += "...";
        else if (ent == "amp") out += '&';
        else if (ent == "lt") out += '<';
        else if (ent == "gt") out += '>';
        else out += ' ';
        continue;
      }
    }
    if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    if (c == ' ' && (out.endsWith(" ") || out.endsWith("\n") || out.length() == 0)) continue;
    if (needIndent) { out += "  "; needIndent = false; }
    out += c;
  }
  return out;
}

String extractTagValue(const String& xml, const String& openTag, const String& closeTag) {
  int a = xml.indexOf(openTag);
  if (a < 0) return "";
  a = xml.indexOf('>', a);
  if (a < 0) return "";
  int b = xml.indexOf(closeTag, a + 1);
  if (b < 0) return "";
  String val = xml.substring(a + 1, b);
  val.trim();
  return val;
}

bool loadEpubManifest(const String& epubPath) {
  epubChapters.clear();
  epubBaseDir = "";
  if (epubZip.openZIP(epubPath.c_str(), zipOpenCB, zipCloseCB, zipReadCB, zipSeekCB) != UNZ_OK) return false;

  String container = readZipEntryString("META-INF/container.xml");
  int fp = container.indexOf("full-path=\"");
  if (fp < 0) { epubZip.closeZIP(); return false; }
  int fpEnd = container.indexOf('"', fp + 11);
  String opfPath = container.substring(fp + 11, fpEnd);
  int slash = opfPath.lastIndexOf('/');
  if (slash >= 0) epubBaseDir = opfPath.substring(0, slash + 1);

  String opf = readZipEntryString(opfPath.c_str());
  String title = extractTagValue(opf, "<dc:title", "</dc:title>");
  if (title.length()) activeBookTitle = title;

  std::vector<String> itemIds, itemHrefs;
  int pos = 0;
  while ((pos = opf.indexOf("<item ", pos)) >= 0) {
    int end = opf.indexOf('>', pos);
    if (end < 0) break;
    String tag = opf.substring(pos, end);
    pos = end + 1;
    int idA = tag.indexOf("id=\"");
    int hrA = tag.indexOf("href=\"");
    if (idA >= 0 && hrA >= 0) {
      String id = tag.substring(idA + 4, tag.indexOf('"', idA + 4));
      String hr = tag.substring(hrA + 6, tag.indexOf('"', hrA + 6));
      itemIds.push_back(id);
      itemHrefs.push_back(hr);
    }
  }

  pos = 0;
  while ((pos = opf.indexOf("<itemref ", pos)) >= 0) {
    int end = opf.indexOf('>', pos);
    if (end < 0) break;
    String tag = opf.substring(pos, end);
    pos = end + 1;
    int refA = tag.indexOf("idref=\"");
    if (refA >= 0) {
      String refId = tag.substring(refA + 7, tag.indexOf('"', refA + 7));
      for (size_t k = 0; k < itemIds.size(); k++) {
        if (itemIds[k] == refId) {
          epubChapters.push_back(epubBaseDir + itemHrefs[k]);
          break;
        }
      }
    }
  }
  epubZip.closeZIP();
  return !epubChapters.empty();
}

void loadChapterIntoBuffer(const BookEntry& book, int chIdx) {
  chapterBuffer = "";
  pageStarts.clear();
  pageStarts.push_back(0);
  currentPageIdx = 0;

  if (book.type == ITEM_EPUB) {
    if (chIdx < 0 || chIdx >= (int)epubChapters.size()) return;
    if (epubZip.openZIP(book.path.c_str(), zipOpenCB, zipCloseCB, zipReadCB, zipSeekCB) == UNZ_OK) {
      String raw = readZipEntryString(epubChapters[chIdx].c_str());
      epubZip.closeZIP();
      chapterBuffer = cleanXhtmlToBookText(raw);
    }
  } else {
    File f = sdMounted ? SD_MMC.open(book.path, "r") : LittleFS.open(book.path, "r");
    if (f) {
      size_t sz = min((size_t)f.size(), (size_t)180000);
      char* b = (char*)ps_malloc(sz + 1);
      if (!b) b = (char*)malloc(sz + 1);
      if (b) {
        f.read((uint8_t*)b, sz);
        b[sz] = '\0';
        chapterBuffer = String(b);
        free(b);
      }
      f.close();
    }
  }
  if (!chapterBuffer.length()) chapterBuffer = "(Empty chapter or file)";
}

// --- SimpleUI Home / Library Screen ---
void drawSimpleUILibrary(bool fullRefresh) {
  epd.setRotation(1); // Portrait 300x400
  if (fullRefresh) { epd.setFullWindow(); partialCount = 0; }
  else { epd.setPartialWindow(0, 0, epd.width(), epd.height()); partialCount++; }

  epd.firstPage();
  do {
    epd.fillScreen(GxEPD_WHITE);

    // SimpleUI Top Status Bar
    epd.setFont(nullptr);
    epd.setTextColor(GxEPD_BLACK);
    epd.setCursor(14, 10);
    epd.printf("SimpleUI  %u Books", (unsigned)library.size());
    epd.setCursor(216, 10);
    epd.printf("%s Bat %d%%", bleConnected ? "BLE" : "...", readBatteryPct());
    epd.drawFastHLine(12, 24, epd.width() - 24, GxEPD_BLACK);

    // Library Shelf (5 books per screen)
    int startIdx = (selectedBookIdx / 5) * 5;
    for (int i = 0; i < 5; i++) {
      int idx = startIdx + i;
      if (idx >= (int)library.size()) break;
      int y = 38 + i * 64;
      bool sel = (idx == selectedBookIdx);
      if (sel) epd.fillRoundRect(12, y, epd.width() - 24, 54, 4, GxEPD_BLACK);
      else epd.drawRoundRect(12, y, epd.width() - 24, 54, 4, GxEPD_BLACK);

      epd.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
      epd.setFont(&FreeSerif9pt7b);
      epd.setCursor(22, y + 24);
      String t = library[idx].title;
      if (t.length() > 26) t = t.substring(0, 24) + "..";
      epd.print(t);

      epd.setFont(nullptr);
      epd.setCursor(22, y + 39);
      epd.print(library[idx].type == ITEM_EPUB ? "EPUB Book" : "TXT Book");
    }

    // SimpleUI Bottom Navigation Strip (4 Buttons + Bluetooth Keyboard)
    epd.setTextColor(GxEPD_BLACK);
    epd.drawFastHLine(12, epd.height() - 32, epd.width() - 24, GxEPD_BLACK);
    epd.setFont(nullptr);
    epd.setCursor(14, epd.height() - 20);
    epd.printf("K1/K3:Move  K2:Open  K4:Margin(%dpx)", MARGIN_X_OPTS[marginLevel]);
  } while (epd.nextPage());
  epd.hibernate();
}

// --- KOReader Reading Screen with Crisp Margins & Status Footer ---
void drawKOReaderPage(bool fullRefresh) {
  int mx = MARGIN_X_OPTS[marginLevel];
  int mt = MARGIN_TOP_OPTS[marginLevel];
  int maxW = epd.width() - (mx * 2);
  int lineH = (fontLevel == 0) ? 19 : 24;
  int maxLines = (epd.height() - mt - 36) / lineH;
  const GFXfont* activeFont = (fontLevel == 0) ? &FreeSerif9pt7b : &FreeSerif12pt7b;

  epd.setRotation(1);
  epd.setFont(activeFont);
  epd.setTextColor(GxEPD_BLACK);

  size_t pos = pageStarts[currentPageIdx];
  std::vector<String> lines;
  String cur = "";
  while ((int)lines.size() < maxLines && pos < chapterBuffer.length()) {
    char c = chapterBuffer[pos++];
    if (c == '\n') { lines.push_back(cur); cur = ""; continue; }
    if (c == ' ') {
      if (cur.length() == 0 && pos < chapterBuffer.length() && chapterBuffer[pos] == ' ') cur += "  ";
      else if (cur.length()) cur += ' ';
      continue;
    }
    size_t wStart = pos - 1;
    String w(c);
    while (pos < chapterBuffer.length() && chapterBuffer[pos] != ' ' && chapterBuffer[pos] != '\n') w += chapterBuffer[pos++];
    int16_t x1, y1; uint16_t tw, th;
    epd.getTextBounds(cur + w, 0, 100, &x1, &y1, &tw, &th);
    if ((int)(x1 + tw) <= maxW) cur += w;
    else {
      cur.trim();
      lines.push_back(cur);
      cur = "";
      pos = wStart;
    }
  }
  if (cur.length() && (int)lines.size() < maxLines) lines.push_back(cur);
  nextOffset = pos;

  if (fullRefresh || partialCount >= 8) { epd.setFullWindow(); partialCount = 0; }
  else { epd.setPartialWindow(0, 0, epd.width(), epd.height()); partialCount++; }

  epd.firstPage();
  do {
    epd.fillScreen(GxEPD_WHITE);
    epd.setFont(activeFont);
    epd.setTextColor(GxEPD_BLACK);
    for (size_t i = 0; i < lines.size(); i++) {
      epd.setCursor(mx, mt + 14 + (int)i * lineH);
      epd.print(lines[i]);
    }

    // KOReader Crisp Status Footer
    epd.drawFastHLine(mx, epd.height() - 28, maxW, GxEPD_BLACK);
    epd.setFont(nullptr);
    int chTotal = max(1, (int)epubChapters.size());
    int pct = (int)((nextOffset * 100) / max((size_t)1, chapterBuffer.length()));
    epd.setCursor(mx, epd.height() - 18);
    epd.printf("Ch %d/%d · Pg %u · %d%% · Bat %d%%",
               currentChapter + 1, chTotal, (unsigned)(currentPageIdx + 1), pct, readBatteryPct());
  } while (epd.nextPage());
  epd.hibernate();
}

void drawQuickMenu() {
  epd.setRotation(1);
  epd.setPartialWindow(30, 80, 240, 220);
  const char* items[5] = {
    "Back to SimpleUI Library",
    marginLevel == 0 ? "Margins: Compact (12px)" : (marginLevel == 1 ? "Margins: KOReader (20px)" : "Margins: Wide (28px)"),
    fontLevel == 0 ? "Font: 9pt Crisp Serif" : "Font: 12pt Large Serif",
    "Clear Ghosting (Full)",
    "Sleep Now"
  };
  epd.firstPage();
  do {
    epd.fillRoundRect(30, 80, 240, 220, 6, GxEPD_WHITE);
    epd.drawRoundRect(30, 80, 240, 220, 6, GxEPD_BLACK);
    epd.setFont(nullptr);
    epd.setTextColor(GxEPD_BLACK);
    epd.setCursor(44, 94);
    epd.print("KOReader Quick Menu");
    epd.drawFastHLine(40, 108, 220, GxEPD_BLACK);
    for (int i = 0; i < 5; i++) {
      int ry = 118 + i * 34;
      bool sel = (i == quickMenuIdx);
      if (sel) epd.fillRoundRect(40, ry, 220, 28, 4, GxEPD_BLACK);
      epd.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
      epd.setCursor(50, ry + 10);
      epd.print(items[i]);
    }
  } while (epd.nextPage());
  epd.hibernate();
}

void scanFolder(fs::FS& fs, const char* dirPath) {
  File dir = fs.open(dirPath);
  if (!dir || !dir.isDirectory()) return;
  File f = dir.openNextFile();
  while (f && library.size() < 40) {
    String name = String(f.name());
    if (!f.isDirectory() && !name.startsWith(".")) {
      String lower = name;
      lower.toLowerCase();
      if (lower.endsWith(".epub") || lower.endsWith(".txt")) {
        String full = (String(dirPath) == "/") ? ("/" + name) : (String(dirPath) + "/" + name);
        if (name.indexOf('/') >= 0) full = name;
        String cleanTitle = name.substring(name.lastIndexOf('/') + 1);
        int dot = cleanTitle.lastIndexOf('.');
        if (dot > 0) cleanTitle = cleanTitle.substring(0, dot);
        library.push_back({ full, cleanTitle, lower.endsWith(".epub") ? ITEM_EPUB : ITEM_TXT });
      }
    }
    f = dir.openNextFile();
  }
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_OFF);
  setCpuFrequencyMhz(160);
  shutdownES3C28PPeripherals();

  pinMode(WAKE_BOOT_PIN, INPUT_PULLUP);
  init4ButtonLadder();

  epdSPI.begin(EPD_SCK, -1, EPD_SDA, EPD_CS);
  epd.epd2.selectSPI(epdSPI, SPISettings(4000000, MSBFIRST, SPI_MODE0));
  epd.init(115200, true, 2, false);

  SD_MMC.setPins(SD_CLK_PIN, SD_CMD_PIN, SD_D0_PIN);
  if (SD_MMC.begin("/sdcard", true)) {
    sdMounted = true;
    scanFolder(SD_MMC, "/");
    scanFolder(SD_MMC, "/Books");
  }
  if (library.empty()) {
    LittleFS.begin(true);
    if (!LittleFS.exists("/welcome.txt")) {
      File f = LittleFS.open("/welcome.txt", "w");
      if (f) {
        f.println("SimpleUI + KOReader + 4-Buttons Ready!\n\nPut .epub or .txt files onto your microSD card (root or /Books), slide it into the left microSD slot, and press Reset.");
        f.close();
      }
    }
    library.push_back({ "/welcome.txt", "Quick Start Guide", ITEM_TXT });
  }

  prefs.begin("ereader", true);
  marginLevel = constrain(prefs.getInt("margin", 1), 0, 2);
  fontLevel = constrain(prefs.getInt("font", 0), 0, 1);
  prefs.end();

  NimBLEDevice::init("PocketReader");
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(new ScanCallbacks());
  scan->setActiveScan(true);
  scan->start(0);

  drawSimpleUILibrary(true);
  lastActivityMs = millis();
}

void openSelectedBook() {
  if (library.empty()) return;
  const BookEntry& b = library[selectedBookIdx];
  activeBookTitle = b.title;
  currentChapter = 0;
  epubChapters.clear();
  if (b.type == ITEM_EPUB) loadEpubManifest(b.path);
  loadChapterIntoBuffer(b, currentChapter);
  uiScreen = SCREEN_READER;
  drawKOReaderPage(true);
}

void loop() {
  if (doBleConnect) {
    doBleConnect = false;
    connectBleKeyboard();
    if (uiScreen == SCREEN_LIBRARY) drawSimpleUILibrary(false);
  }

  int act = pendingAction;
  pendingAction = 0;
  if (act == 0) act = read4Buttons();
  if (act == 0) act = readBuiltInBootButton();

  if (act == 9) {
    epd.hibernate();
    esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);
    esp_deep_sleep_start();
  }

  if (act != 0) {
    lastActivityMs = millis();
    if (uiScreen == SCREEN_LIBRARY) {
      if (act == 1) { selectedBookIdx = (selectedBookIdx + 1) % library.size(); drawSimpleUILibrary(false); }
      else if (act == 2) { selectedBookIdx = (selectedBookIdx - 1 + library.size()) % library.size(); drawSimpleUILibrary(false); }
      else if (act == 3) { openSelectedBook(); }
      else if (act == 4 || act == 5 || act == 6) {
        marginLevel = (marginLevel + 1) % 3;
        prefs.begin("ereader", false); prefs.putInt("margin", marginLevel); prefs.end();
        drawSimpleUILibrary(act == 6);
      }
    } else if (uiScreen == SCREEN_READER) {
      if (act == 1) {
        if (nextOffset < chapterBuffer.length()) {
          currentPageIdx++;
          if (currentPageIdx >= pageStarts.size()) pageStarts.push_back(nextOffset);
          drawKOReaderPage(false);
        } else if (currentChapter + 1 < (int)epubChapters.size()) {
          currentChapter++;
          loadChapterIntoBuffer(library[selectedBookIdx], currentChapter);
          drawKOReaderPage(true);
        }
      } else if (act == 2) {
        if (currentPageIdx > 0) { currentPageIdx--; drawKOReaderPage(false); }
        else if (currentChapter > 0) {
          currentChapter--;
          loadChapterIntoBuffer(library[selectedBookIdx], currentChapter);
          drawKOReaderPage(true);
        }
      } else if (act == 3) {
        uiScreen = SCREEN_QUICKMENU;
        quickMenuIdx = 0;
        drawQuickMenu();
      } else if (act == 4) {
        uiScreen = SCREEN_LIBRARY;
        drawSimpleUILibrary(true);
      } else if (act == 5) {
        marginLevel = (marginLevel + 1) % 3;
        prefs.begin("ereader", false); prefs.putInt("margin", marginLevel); prefs.end();
        pageStarts.clear(); pageStarts.push_back(0); currentPageIdx = 0;
        drawKOReaderPage(true);
      } else if (act == 6) {
        drawKOReaderPage(true);
      }
    } else if (uiScreen == SCREEN_QUICKMENU) {
      if (act == 1) { quickMenuIdx = (quickMenuIdx + 1) % 5; drawQuickMenu(); }
      else if (act == 2) { quickMenuIdx = (quickMenuIdx + 4) % 5; drawQuickMenu(); }
      else if (act == 4) { uiScreen = SCREEN_READER; drawKOReaderPage(true); }
      else if (act == 3) {
        if (quickMenuIdx == 0) { uiScreen = SCREEN_LIBRARY; drawSimpleUILibrary(true); }
        else if (quickMenuIdx == 1) {
          marginLevel = (marginLevel + 1) % 3;
          prefs.begin("ereader", false); prefs.putInt("margin", marginLevel); prefs.end();
          pageStarts.clear(); pageStarts.push_back(0); currentPageIdx = 0;
          uiScreen = SCREEN_READER; drawKOReaderPage(true);
        } else if (quickMenuIdx == 2) {
          fontLevel = (fontLevel + 1) % 2;
          prefs.begin("ereader", false); prefs.putInt("font", fontLevel); prefs.end();
          pageStarts.clear(); pageStarts.push_back(0); currentPageIdx = 0;
          uiScreen = SCREEN_READER; drawKOReaderPage(true);
        } else if (quickMenuIdx == 3) {
          uiScreen = SCREEN_READER; drawKOReaderPage(true);
        } else if (quickMenuIdx == 4) {
          epd.hibernate();
          esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);
          esp_deep_sleep_start();
        }
      }
    }
  }

  if (millis() - lastActivityMs > AUTO_SLEEP_MS) {
    epd.hibernate();
    esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);
    esp_deep_sleep_start();
  }
  delay(20);
}