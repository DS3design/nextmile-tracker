// Next Mile mile tracker: shows a runner's watch miles for the current year on an Elecrow CrowPanel Advance 7".
#include <Arduino.h>
#include <ESPmDNS.h>
#include <JPEGDEC.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <time.h>

#include <algorithm>

#include "app.h"
#include "board.h"
#include "clockchip.h"
#include "ledfx.h"
#include <esp_sntp.h>
#include "activities.h"
#include "extras.h"
#include "net.h"
#include "ota.h"
#include "source.h"
#include "tz.h"
#include "ui.h"
#include "web.h"

namespace {

enum class Screen { None, WifiList, WifiPass, WifiPhone, Joining, Connecting, Clock, WifiRetry, Link, Main, Weather, Together, Night, Settings, Scan, Entry, NotConfigured };

const uint32_t RECENT_EVERY_MS = 30UL * 60 * 1000;
const uint32_t FULL_EVERY_MS = 24UL * 60 * 60 * 1000;
const uint32_t INFO_TIMEOUT_MS = 60UL * 1000;
const uint32_t OTA_FIRST_MS = 3UL * 60 * 1000, OTA_EVERY_MS = 24UL * 60 * 60 * 1000, HEALTHY_MS = 2UL * 60 * 1000;
const uint32_t HOLD_SHOW_MS = 2000, HOLD_RESET_MS = 10000, TAP_MAX_MS = 1500;

#define lcd (board::lcd())  // the board version is only known once board::detect() runs
WiFiManager wm;
Preferences prefs;
JPEGDEC jpeg;

Screen shown = Screen::None;
bool settingsOpen = false;

// On-screen settings (Screen::Settings). Rows are rebuilt each draw; setIds maps each row to a SetId.
enum SetTab { T_GOAL, T_RUN, T_SCR, T_LED, T_WX, T_SYS };
const char* const SET_TABS[] = {"GOAL", "RUNNERS", "SCREEN", "LIGHTS", "WEATHER", "SYSTEM"};
enum SetId {
  S_PICK, S_NAME, S_GOAL, S_KINDS, S_LINK, S_DUO, S_SHARED, S_THEME, S_THEME2, S_BRIGHT, S_ADIM, S_NIGHT, S_PHOTO,
  S_LEDON, S_LEDFX, S_LEDN, S_BUZZ, S_PLACE, S_PLACE2, S_TZ, S_WIFI, S_OTA, S_SYNC, S_PHONE, S_ERASE
};
ui::SetRow setRows[9];
int setIds[9], setCount = 0, setTab = 0, setRunner = 0;
char setVals[9][44];
char setLbls[9][48];
bool setEraseArm = false;
char setStatusBuf[60] = "";

// A "scan this code" page while settings are open.
int scanWhat = 0;  // 0 link a watch, 1 photo, 2 phone settings
bool scanOpen = false;

// Text entry on the keyboard.
bool entryOpen = false;
int entryField = -1;
String entryBuf;
uint32_t infoSince = 0;
bool dirty = true;

bool wifiFailed = false, wifiTrying = false;
// Touchscreen WiFi setup.
enum class SetupView { List, Pass, Phone };
SetupView setupView = SetupView::List;
std::vector<ui::WifiNet> nets;
int netFirst = 0, kbLayer = 0;
bool scanning = false, joining = false;
String pickSsid, pickPass, listErr, passErr;
uint32_t joinAt = 0;
bool portalActive = false, netUp = false, everConnected = false, wifiSaved = false;
uint32_t wifiTryAt = 0;
bool wantPortal = false, wantReset = false;
uint32_t bootMs = 0;
bool syncing = false, loadingShown = false;

// Sync state for each runner (two-runner mode). The provider and run cache hold one runner at a time,
// so each runner's totals are kept here for drawing.
struct Runner {
  bool wantFull = true, wantRecent = false, needRelink = false, syncedOnce = false, bootSync = true, reloadAll = false;
  uint32_t lastFull = 0, lastRecent = 0, lastSyncAt = 0, backoffUntil = 0;
  src::Result lastResult = src::OK;
  bool linked = false;
  src::Kind kind = src::NONE;
  String athlete;
  acts::Totals tot;
  float todayM = 0, weekM = 0, monthM = 0;
  int32_t statDay = 0;  // local day number those were counted on
};
Runner run[2];
int soloRunner = -1;  // duo tap cycle: -1 both, 0 runner 1 fullscreen, 1 runner 2 fullscreen; next tap opens settings, then back to both
bool wxOpen = false, wxTabHourly = false;  // full-screen weather page, 10-day vs hourly tab
int wxRunner = 0;  // whose weather the open weather page shows

const char* key(const char* k, int i) {  // per-runner prefs key: runner 2 gets a "1" on the end
  static char b[16];
  snprintf(b, sizeof b, "%s%s", k, i ? "1" : "");
  return b;
}

// Local wall-clock seconds (what activity start times are stored in).
int32_t localNow() {
  time_t t = time(nullptr);
  tm l;
  localtime_r(&t, &l);
  return acts::daysFromCivil(l.tm_year + 1900, l.tm_mon + 1, l.tm_mday) * 86400 + l.tm_hour * 3600 + l.tm_min * 60 + l.tm_sec;
}

// Copy what's loaded for the current runner, so both can be drawn without switching.
void snap() {
  Runner& r = run[src::current()];
  if (time(nullptr) > 1700000000) {
    const int32_t day = localNow() / 86400;
    time_t t = time(nullptr);
    tm l;
    localtime_r(&t, &l);
    r.todayM = acts::since(day * 86400);
    r.weekM = acts::since((day - (day + 3) % 7) * 86400);  // since Monday; day 0 was a Thursday
    r.monthM = acts::since(acts::daysFromCivil(l.tm_year + 1900, l.tm_mon + 1, 1) * 86400);
    r.statDay = day;
  }
  r.tot = acts::totals();
  r.linked = src::linked();
  r.kind = src::kind();
  r.athlete = src::athleteName();
}

// Two runners on screen: the mode is on and both have linked.
bool duoShown() { return app::cfg.duo && run[0].linked && run[1].linked; }
bool anyData() { return run[0].linked && !run[0].needRelink; }

bool pressed = false;
uint32_t pressStart = 0, lastTouch = 0;
int holdShown = -1;

int jpegYOffset = 0, jpegXOffset = 0;
int blNow = -1;
bool swallowTap = false;

void applyBacklight() {
  int b = extras::backlight();
  if (b != blNow) lcd.setBrightness(blNow = b);
}

bool timeValid() { return time(nullptr) > 1700000000; }

int localYear() {
  time_t t = time(nullptr);
  struct tm tmv;
  localtime_r(&t, &tmv);
  return tmv.tm_year + 1900;
}

int jpegDraw(JPEGDRAW* p) {
  lcd.pushImage(p->x + jpegXOffset, p->y + jpegYOffset, p->iWidth, p->iHeight, (lgfx::swap565_t*)p->pPixels);
  return 1;
}

// Intro frames decode straight into a raw RGB565 framebuffer (strided MCU-tile
// writes) so playback can flip between two scanout buffers instead of drawing
// through the UI framebuffer.
static uint8_t* rawFb = nullptr;
static int rawX0 = 0, rawY0 = 0, rawW = 0;

int jpegDrawRaw(JPEGDRAW* p) {
  // Write mirrored: the display scanout is rotated 180 deg (board upside-down
  // in the 2.0 case), so decoding each tile flipped both ways lands the frame
  // in scanout order with no separate reverse-copy pass.
  static int rawH = 0;
  if (!rawH) rawH = lcd.height();
  for (int j = 0; j < p->iHeight; j++) {
    uint16_t* dst = (uint16_t*)rawFb + (rawH - 1 - (rawY0 + p->y + j)) * rawW + (rawW - (rawX0 + p->x + p->iWidth));
    const uint16_t* srcp = (const uint16_t*)p->pPixels + j * p->iWidth;
    for (int k = 0; k < p->iWidth; k++) dst[k] = srcp[p->iWidth - 1 - k];
  }
  return 1;
}

extern "C" uint8_t* lgfx_rgb_scanout_fb();
extern "C" void lgfx_rgb_flip_scanout(uint8_t* fb);
extern "C" void lgfx_rgb_flip_scanout_direct(uint8_t* fb);
extern "C" void lgfx_rgb_present();

// Draws the JPEG centred on the screen.
bool drawJpeg(uint8_t* buf, size_t len, int scaleOpt = 0) {
  if (!jpeg.openRAM(buf, len, jpegDraw)) return false;
  const int shift = scaleOpt == JPEG_SCALE_HALF ? 1 : scaleOpt == JPEG_SCALE_QUARTER ? 2 : scaleOpt == JPEG_SCALE_EIGHTH ? 3 : 0;
  jpegXOffset = (lcd.width() - (jpeg.getWidth() >> shift)) / 2;
  jpegYOffset = (lcd.height() - (jpeg.getHeight() >> shift)) / 2;
  jpeg.setPixelType(RGB565_BIG_ENDIAN);
  lcd.startWrite();
  jpeg.decode(0, 0, scaleOpt);
  lcd.endWrite();
  jpeg.close();
  return true;
}

int32_t touchX = 0, touchY = 0, pressX = 0, pressY = 0;

bool touched() {
  int32_t x, y;
  if (!lcd.getTouch(&x, &y)) return false;
#if defined(PANEL_ST7789)
  y = lcd.height() - 1 - y;  // 2-USB boards: touch Y runs bottom-to-top
#else
  // board mounts rotated 180 deg in the 2.0 case: invert both touch axes
  x = lcd.width() - 1 - x;
  y = lcd.height() - 1 - y;
#endif
  touchX = x;
  touchY = y;
  return true;
}

void fade(int from, int to, int ms) {
  const int steps = 20;
  for (int i = 1; i <= steps; i++) {
    lcd.setBrightness(from + (to - from) * i / steps);
    delay(ms / steps);
  }
}

// intro.bin: u32 frame count, u32 fps, u32 sizes[count], then the JPEG frames (560x315,
// shown centered). Frames decode into one of two PSRAM buffers while the LCD DMA scans
// out the other; the scanout source flips at the next vsync, so a frame is always whole.
bool playIntro() {
  File f = LittleFS.open("/intro.bin", "r");
  if (!f) return false;
  uint32_t hdr[2];
  if (f.read((uint8_t*)hdr, 8) != 8 || hdr[0] == 0 || hdr[0] > 2000 || hdr[1] == 0) return false;
  std::vector<uint32_t> sizes(hdr[0]);
  f.read((uint8_t*)sizes.data(), hdr[0] * 4);
  uint32_t maxSize = 0;
  for (uint32_t s : sizes) maxSize = max(maxSize, s);
  uint8_t* buf = (uint8_t*)malloc(maxSize);
  const size_t FB_BYTES = (size_t)lcd.width() * lcd.height() * 2;
  uint8_t* b0 = (uint8_t*)heap_caps_malloc(FB_BYTES, MALLOC_CAP_SPIRAM);
  uint8_t* b1 = (uint8_t*)heap_caps_malloc(FB_BYTES, MALLOC_CAP_SPIRAM);
  if (!buf || !b0 || !b1) {
    free(buf);
    if (b0) heap_caps_free(b0);
    if (b1) heap_caps_free(b1);
    return false;
  }
  memset(b0, 0, FB_BYTES);
  memset(b1, 0, FB_BYTES);
  rawW = lcd.width();
  const uint32_t frameMs = 1000 / hdr[1];
  lcd.setBrightness(app::cfg.bright);
  uint8_t* mainFb = lgfx_rgb_scanout_fb();
  lgfx_rgb_flip_scanout_direct(b0);  // black, takes effect at the next vsync
  delay(30);
  uint32_t t0 = millis();
  bool skipped = false;
  uint8_t* back = b1;
  for (uint32_t i = 0; i < hdr[0] && !skipped; i++) {
    if (f.read(buf, sizes[i]) != sizes[i]) break;
    // no per-frame clear: frames share one centered window and the margins stay black
    if (jpeg.openRAM(buf, sizes[i], jpegDrawRaw)) {
      rawFb = back;
      rawX0 = (lcd.width() - jpeg.getWidth()) / 2;
      rawY0 = (lcd.height() - jpeg.getHeight()) / 2;
      jpeg.setPixelType(RGB565_BIG_ENDIAN);
      jpeg.decode(0, 0, 0);
      jpeg.close();
      lgfx_rgb_flip_scanout_direct(back);  // frame is already in scanout order
      back = back == b0 ? b1 : b0;
    }
    int32_t wait = (int32_t)(t0 + (i + 1) * frameMs - millis());
    if (wait > 0) delay(wait);
    if (i > 10 && touched()) skipped = true;
  }
  lgfx_rgb_flip_scanout(mainFb);
  delay(30);
  free(buf);
  heap_caps_free(b0);
  heap_caps_free(b1);
  f.close();
  lcd.fillScreen(TFT_BLACK);
  fade(app::cfg.bright, 0, 250);
  return true;
}

void splash() {
  File f = LittleFS.open("/nextmile.jpg", "r");
  if (!f) return;
  size_t n = f.size();
  uint8_t* buf = (uint8_t*)malloc(n);
  if (buf && f.read(buf, n) == n) {
    lcd.fillScreen(TFT_BLACK);
    drawJpeg(buf, n, JPEG_SCALE_HALF);
    lgfx_rgb_present();  // with double buffering nothing shows until presented
    fade(0, app::cfg.bright, 300);
    for (int i = 0; i < 20 && !touched(); i++) delay(100);
    fade(app::cfg.bright, 0, 250);
  }
  free(buf);
  f.close();
}

void loadSettings() {
  Settings& c = app::cfg;
  c.name = prefs.getString("name", "");
  c.tz = prefs.getString("tz", DEFAULT_TZ);
  c.tzManual = prefs.getBool("tzm", false);
  c.goalMi = prefs.getFloat("goal", 0);
  c.bright = prefs.getUChar("bright", 200);
  c.kinds = prefs.getUChar("kinds", prefs.getBool("walks", false) ? 3 : 1);
  c.theme = prefs.getUChar("theme", 0);
  c.theme2 = prefs.getUChar("theme2", 0);
  c.autoDim = prefs.getBool("adim", true);
  c.led = prefs.getUChar("led", 1);
  c.place = prefs.getString("place", "");
  c.placeName = prefs.getString("placeN", "");
  c.lat = prefs.getFloat("lat", 0);
  c.lon = prefs.getFloat("lon", 0);
  c.place2 = prefs.getString("place2", "");
  c.placeName2 = prefs.getString("placeN2", "");
  c.lat2 = prefs.getFloat("lat2", 0);
  c.lon2 = prefs.getFloat("lon2", 0);
  c.duo = prefs.getBool("duo", false);
  c.name2 = prefs.getString("name1", "");
  c.goalMi2 = prefs.getFloat("goal1", 0);
  c.kinds2 = prefs.getUChar("kinds1", 1);
  c.sharedGoal = prefs.getFloat("shared", 0);
  c.nightClock = prefs.getBool("nightclk", true);
  c.ledFx = prefs.getUChar("ledfx", ledfx::MIX);
  c.ledCount = prefs.getUChar("ledn", 10);
  c.buzzFx = prefs.getBool("buzzfx", false);
  ui::setTheme(c.theme);
}

// Styling and small helpers for the WiFi setup pages on the phone.
const char PORTAL_HEAD[] PROGMEM =
    "<style>body{font-size:17px}.wrap{max-width:440px;width:92%}h1{font-size:1.6rem;margin:.6em 0 .3em}"
    ".big{font-size:1.15rem}.hint{color:#aaa;font-size:1rem}"
    "button,input[type=submit]{background:#e4002b;border-radius:10px;line-height:3rem;font-size:1.2rem}"
    "button.ghost{background:transparent;border:2px solid #888;color:inherit;margin-top:8px}"
    "input{font-size:1.1rem;padding:12px}label[for=s],label[for=p]{display:block;margin-top:14px;font-weight:bold}"
    ".wrap>div>a{font-size:1.2rem;display:inline-block;padding:8px 0}</style>"
    "<script>addEventListener('DOMContentLoaded',function(){var w=document.querySelector('.wrap');"
    "if(!w||w.querySelector('h1'))return;var h=document.createElement('h1');h.textContent=document.title;"
    "w.insertBefore(h,w.firstChild);if(location.pathname=='/wifi'){var p=document.createElement('p');"
    "p.className='big';p.textContent='Tap your home WiFi name below, then type its password.';h.after(p)}});"
    "addEventListener('submit',function(e){var b=e.target.querySelector('button');if(b&&/\\/wifi(\\?|$)/.test(e.target.action))"
    "b.textContent='Looking for WiFi... (about 10 seconds)'});"
    "addEventListener('click',function(e){if(e.target.getAttribute&&e.target.getAttribute('data-ssid')!==null)"
    "setTimeout(function(){var p=document.getElementById('p');if(!p.disabled)p.focus()},50)});</script>";

void startScan() {
  scanning = true;
  nets.clear();
  netFirst = 0;
  if (setupView == SetupView::List) shown = Screen::None;
}

// Scans once "Looking for WiFi..." is on screen. Blocking: the async scan never finished alongside the setup WiFi.
void pollScan() {
  if (!scanning || (setupView == SetupView::List && shown != Screen::WifiList)) return;
  WiFi.scanDelete();
  const int n = WiFi.scanNetworks(false, false, false, 300);
  Serial.printf("wifi scan returned %d\n", n);
  scanning = false;
  for (int i = 0; i < n; i++) {
    String id = WiFi.SSID(i);
    if (!id.length()) continue;
    auto it = std::find_if(nets.begin(), nets.end(), [&](const ui::WifiNet& w) { return id == w.ssid; });
    if (it != nets.end()) {
      it->rssi = max(it->rssi, (int)WiFi.RSSI(i));
      continue;
    }
    ui::WifiNet w;
    strlcpy(w.ssid, id.c_str(), sizeof w.ssid);
    w.rssi = WiFi.RSSI(i);
    w.open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    nets.push_back(w);
  }
  std::sort(nets.begin(), nets.end(), [](const ui::WifiNet& a, const ui::WifiNet& b) { return a.rssi > b.rssi; });
  WiFi.scanDelete();
  Serial.printf("wifi scan: %d found\n", (int)nets.size());
  if (setupView == SetupView::List) shown = Screen::None;
}

void startPortal() {
  wantPortal = false;
  wifiTrying = false;
  web::stop();
  MDNS.end();
  netUp = false;
  settingsOpen = false;
  shown = Screen::None;
  wm.setConfigPortalBlocking(false);
  wm.setConnectTimeout(20);
  wm.setCaptivePortalEnable(true);
  wm.setDarkMode(true);
  wm.setShowInfoErase(false);
  wm.setShowInfoUpdate(false);
  wm.setTitle("Set up your tracker");
  wm.setCustomHeadElement(PORTAL_HEAD);
  wm.setPreSaveConfigCallback([] {
    wifiTrying = true;
    lcd.startWrite();
    ui::message(lcd, "Connecting...", "Joining your home WiFi.", "This takes about 20 seconds.");
    lcd.endWrite();
    shown = Screen::None;
  });
  wm.setHostname("nextmile");
  // A public-range address: some Android phones (Samsung) won't pop up a sign-in page for a private one.
  wm.setAPStaticIPConfig(IPAddress(4, 3, 2, 1), IPAddress(4, 3, 2, 1), IPAddress(255, 255, 255, 0));
  wm.setDebugOutput(true, WM_DEBUG_DEV);
  static std::vector<const char*> menu = {"wifi"};
  wm.setMenu(menu);
  wm.startConfigPortal(AP_NAME);
  portalActive = true;
  startScan();
}

void joinWifi(const String& ssid, const String& pass) {
  Serial.printf("joining %s\n", ssid.c_str());
  pickSsid = ssid;
  if (portalActive) {
    wm.stopConfigPortal();
    portalActive = false;
  }
  WiFi.mode(WIFI_STA);
  WiFi.persistent(true);
  WiFi.begin(ssid.c_str(), pass.c_str());
  joining = true;
  joinAt = millis();
}

void checkJoin() {
  const wl_status_t st = WiFi.status();
  const uint32_t since = millis() - joinAt;
  if (st == WL_CONNECTED) {
    joining = false;
    wifiSaved = true;
    pickPass = "";
    return;
  }
  const bool bad = (st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL) && since > 6000;
  if (!bad && since < 25000) return;
  joining = false;
  WiFi.disconnect(false, true);  // don't keep a password that didn't work
  wifiSaved = false;
  Serial.printf("join failed (status %d)\n", (int)st);
  startPortal();
  if (st == WL_NO_SSID_AVAIL) {
    listErr = "Couldn't reach " + pickSsid + ". Try again.";
  } else {
    passErr = "Wrong password. Try again.";
    setupView = SetupView::Pass;
  }
}

// Lights the key under the finger while it's down, like a phone keyboard; the key types when the finger lifts.
int keyCode = ui::KB_NONE, keyX = 0, keyY = 0;
void trackKey() {
  const int code = ui::wifiKeyHit(touchX, touchY, kbLayer);
  if (code == keyCode) return;
  lcd.startWrite();
  if (keyCode != ui::KB_NONE) ui::wifiKeyFlash(lcd, keyX, keyY, kbLayer, false);
  if (code != ui::KB_NONE) ui::wifiKeyFlash(lcd, touchX, touchY, kbLayer, true);
  lcd.endWrite();
  keyCode = code;
  keyX = touchX;
  keyY = touchY;
}

void setupTap() {
  if (setupView == SetupView::List) {
    const int hit = ui::wifiListHit(touchX, touchY, nets.size(), netFirst);
    if (hit >= 0) {
      const ui::WifiNet& w = nets[hit];
      listErr = "";
      if (w.open) return joinWifi(w.ssid, "");
      if (pickSsid != w.ssid) pickPass = "";
      pickSsid = w.ssid;
      passErr = "";
      kbLayer = 0;
      setupView = SetupView::Pass;
    } else if (hit == ui::LIST_AGAIN) {
      listErr = "";
      startScan();
    } else if (hit == ui::LIST_MORE) {
      netFirst += ui::NET_ROWS;
      if (netFirst >= (int)nets.size()) netFirst = 0;
      shown = Screen::None;
    } else if (hit == ui::LIST_PHONE) {
      setupView = SetupView::Phone;
    }
    return;
  }
  if (setupView == SetupView::Phone) {
    if (touchY >= 372) setupView = SetupView::List;
    return;
  }
  const int k = ui::wifiKeyHit(touchX, touchY, kbLayer);
  keyCode = ui::KB_NONE;
  if (k == ui::KB_NONE) return;
  if (k == ui::KB_BACK) {
    setupView = SetupView::List;
    return;
  }
  if (k == ui::KB_OK) {
    if (pickPass.length()) return joinWifi(pickSsid, pickPass);
    lcd.startWrite();
    ui::wifiKeyFlash(lcd, touchX, touchY, kbLayer, false);
    lcd.endWrite();
    return;
  }
  const int was = kbLayer;
  if (k == ui::KB_SHIFT) kbLayer = kbLayer < 2 ? kbLayer ^ 1 : kbLayer == 2 ? 3 : 2;
  else if (k == ui::KB_SYM) kbLayer = kbLayer < 2 ? 2 : 0;
  else if (k == ui::KB_DEL) pickPass.remove(pickPass.length() ? pickPass.length() - 1 : 0);
  else if (pickPass.length() < 63) {
    pickPass += (char)k;
    if (kbLayer == 1) kbLayer = 0;  // shift is for one letter, like a phone keyboard
  }
  lcd.startWrite();
  if (kbLayer != was) ui::wifiKeyboard(lcd, kbLayer);
  else ui::wifiKeyFlash(lcd, touchX, touchY, kbLayer, false);
  ui::wifiPasswordField(lcd, pickPass.c_str());
  lcd.endWrite();
}

void factoryReset() {
  ui::message(lcd, "Erasing...", "Removing WiFi, watch link and settings.", nullptr);
  for (int i = 1; i >= 0; i--) {
    src::use(i);
    src::unlink();
  }
  prefs.clear();
  LittleFS.remove("/photo.jpg");
  wm.resetSettings();
  delay(500);
  ESP.restart();
}

// Photo behind the miles: /photo.jpg (800x480, sized by the phone page) decoded once into PSRAM.
uint16_t* photo = nullptr;
int phXOff = 0, phYOff = 0;  // centering for scaled-down photos
int photoDraw(JPEGDRAW* p) {
  for (int y = 0; y < p->iHeight; y++) {
    int dy = p->y + phYOff + y;
    if (dy < 0 || dy >= 480) continue;
    for (int x = 0; x < p->iWidth; x++) {
      int dx = p->x + phXOff + x;
      if (dx < 0 || dx >= 800) continue;
      photo[dy * 800 + dx] = p->pPixels[y * p->iWidth + x];
    }
  }
  return 1;
}

void decodePhotoJpeg() {
  if (!photo) photo = (uint16_t*)ps_malloc(800 * 480 * 2);
  memset(photo, 0, 800 * 480 * 2);
  int w = jpeg.getWidth(), h = jpeg.getHeight();
  int scale = 0;
  while (scale < 3 && ((w >> scale) > 800 || (h >> scale) > 480)) scale++;
  phXOff = (800 - (w >> scale)) / 2;
  phYOff = (480 - (h >> scale)) / 2;
  jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
  jpeg.decode(0, 0, scale == 1 ? JPEG_SCALE_HALF : scale == 2 ? JPEG_SCALE_QUARTER : scale == 3 ? JPEG_SCALE_EIGHTH : 0);
  jpeg.close();
}

void loadPhoto() {
  ui::setBackdrop(nullptr);
  File f = LittleFS.open("/photo.jpg", "r");
  if (!f) return;
  const size_t n = f.size();
  uint8_t* buf = (uint8_t*)ps_malloc(n);
  bool ok = buf && photo && f.read(buf, n) == n && jpeg.openRAM(buf, n, photoDraw);
  if (ok) {
    memset(photo, 0, 800 * 480 * 2);
    phXOff = phYOff = 0;
    jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
    ok = jpeg.decode(0, 0, 0);
    jpeg.close();
  }
  Serial.printf("photo %s\n", ok ? "loaded" : "failed");
  if (ok) ui::setBackdrop(photo);
  free(buf);
  f.close();
}

// Photo slideshow from the microSD card: JPEGs in /photos cycle behind the
// miles. SD is SPI on GPIO4/5/6 with its CS hardwired (always selected), so
// GPIO8 is passed to the library as a dummy CS pin. Requires the DIP switches
// in TF-Card position (S1=1, S0=1) — that disconnects the UART1-OUT port, so
// the LED strip and the slideshow can't run at the same time.
std::vector<String> sdPhotos;
int sdIdx = -1;
uint32_t slideAt = 0;
const uint32_t SLIDE_MS = 5 * 60 * 1000;

void* jfOpen(const char* fn, int32_t* size) {
  File* f = new File(SD.open(fn, "r"));
  if (!f || !*f) { delete f; return nullptr; }
  *size = f->size();
  return f;
}
void jfClose(void* h) { File* f = (File*)h; f->close(); delete f; }
int32_t jfRead(JPEGFILE* p, uint8_t* buf, int32_t len) { return ((File*)p->fHandle)->read(buf, len); }
int32_t jfSeek(JPEGFILE* p, int32_t pos) { ((File*)p->fHandle)->seek(pos); return pos; }

void sdScan() {
  SPI.begin(5, 4, 6, -1);  // SCK, MISO, MOSI
  if (!SD.begin(8, SPI, 4000000)) {  // dummy CS on GPIO8 (card CS is tied)
    Serial.println("sd: no card or wrong DIP position");
    return;
  }
  File dir = SD.open("/photos");
  const bool inPhotos = (bool)dir;
  if (!dir) dir = SD.open("/");
  while (File e = dir.openNextFile()) {
    if (!e.isDirectory()) {
      String n = e.name();
      String low = n;
      low.toLowerCase();
      if (low.endsWith(".jpg") || low.endsWith(".jpeg")) {
        if (n[0] != '/') n = String(inPhotos ? "/photos/" : "/") + n;
        sdPhotos.push_back(n);
      }
    }
    e.close();
  }
  dir.close();
  Serial.printf("sd: %d photos\n", (int)sdPhotos.size());
}

bool sdSlideNext() {
  if (sdPhotos.empty()) return false;
  sdIdx = (sdIdx + 1) % sdPhotos.size();
  bool ok = jpeg.open(sdPhotos[sdIdx].c_str(), jfOpen, jfClose, jfRead, jfSeek, photoDraw);
  if (ok) decodePhotoJpeg();
  Serial.printf("slide %s %s\n", sdPhotos[sdIdx].c_str(), ok ? "ok" : "failed");
  if (ok) ui::setBackdrop(photo);
  return ok;
}

void onNetUp() {
  netUp = true;
  wifiSaved = true;
  everConnected = true;
  sntp_set_time_sync_notification_cb([](timeval*) { clockchip::save(); });  // keep the clock chip right
  configTzTime(app::cfg.tz.c_str(), "pool.ntp.org", "time.google.com", "time.nist.gov");
  MDNS.begin("nextmile");
  MDNS.addService("http", "tcp", 80);
  web::begin();
  dirty = true;
}

// LED celebrations: a new run, every 100 miles, reaching the goal, passing last year's total.
void checkEvents(int i, int prevRuns, float prevMi) {
  const acts::Totals& t = acts::totals();
  if (t.runs <= prevRuns) return;
  const float mi = t.meters / 1609.344f;
  UiData d = app::uiData(i);
  bool big = floorf(mi / 100) > floorf(prevMi / 100) || (d.goal_mi > 0 && prevMi < d.goal_mi && mi >= d.goal_mi) ||
             (d.last_year_mi > 0 && prevMi <= d.last_year_mi && mi > d.last_year_mi);
  Serial.printf("new miles: %d -> %d activities%s\n", prevRuns, (int)t.runs, big ? " (milestone)" : "");
  if (big) extras::milestone();
  else extras::newRun();
  prefs.putUInt("partyAt", (uint32_t)time(nullptr));  // so a restart doesn't cut the celebration short
}

// Light confetti over the main screen while new miles are being celebrated.
void confetti() {
  static bool on = false;
  const bool want = (shown == Screen::Main || shown == Screen::Together) && extras::celebrating() && blNow > 0;
  if (!want && !on) return;
  lcd.startWrite();
  // Present is a full-frame buffer copy — only pay for it when pixels changed.
  const bool moved = want ? ui::confettiStep(lcd, millis()) : (ui::confettiClear(lcd), true);
  lcd.endWrite();
  if (moved) lgfx_rgb_present();
  on = want;
}

void updatePace() {
  static uint32_t last = 0;
  if (last && millis() - last < 60000) return;
  last = millis();
  if (!timeValid()) return;
  time_t now = time(nullptr);
  static bool resumed = false;
  if (!resumed) {
    resumed = true;
    const uint32_t at = prefs.getUInt("partyAt", 0), age = (uint32_t)now - at;
    if (at && age < extras::NEWRUN_MS / 1000) extras::newRun(age * 1000);
  }
  struct tm tmv;
  localtime_r(&now, &tmv);
  int y = tmv.tm_year + 1900;
  int days = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365;
  float frac = (tmv.tm_yday + (tmv.tm_hour * 60 + tmv.tm_min) / 1440.0f) / days;
  bool ahead = false;  // the light glows while anyone on screen is ahead of goal pace
  for (int i = 0; i < app::runners(); i++) {
    UiData d = app::uiData(i);
    ahead = ahead || (run[i].linked && d.goal_mi > 0 && d.ytd_m / 1609.344f >= d.goal_mi * frac);
  }
  extras::setAhead(ahead);
}


void drawLoading() {
  ui::message(lcd, "Loading your miles...", "Adding up this year so far.", "This can take a minute.");
  shown = Screen::None;
  loadingShown = true;
}


void maybeSync(int i) {
  Runner& R = run[i];
  if (!R.linked || R.needRelink || !netUp || !timeValid()) return;
  uint32_t now = millis();
  if ((int32_t)(R.backoffUntil - now) > 0) return;
  const int y = localYear();
  const acts::Totals& t = R.tot;
  const int prevYear = t.year, prevRuns = t.runs;
  const float prevMi = t.meters / 1609.344f;
  const bool hadData = R.syncedOnce || prevYear == y;  // this year's cache survives a power-off, so new miles found at power-up count
  if (R.bootSync) {  // a full re-read of the year at every power-up is slow, so skip it if one ran today
    R.bootSync = false;
    uint32_t at = prefs.getUInt(key("fullAt", i), 0);
    if (R.wantFull && t.year == y && at && (uint32_t)time(nullptr) - at < FULL_EVERY_MS / 1000) {
      R.wantFull = false;
      R.wantRecent = true;
      R.lastFull = now;
    }
  }
  bool full = R.wantFull || t.year != y || now - R.lastFull > FULL_EVERY_MS;
  bool recent = R.wantRecent || now - R.lastRecent > RECENT_EVERY_MS;
  bool lastYear = t.lastYear != y - 1;
  if (!full && !recent && !lastYear) return;
  src::use(i);

  const bool reread = R.reloadAll;  // also redo last year, which is otherwise read only once
  if (t.year == 0 || reread) drawLoading();  // always show progress; a frozen settings page reads as a crash
  R.reloadAll = false;
  src::Result r = src::OK;
  syncing = true;
  if (full || recent) r = src::sync(y, full, app::kindsOf(i));
  if (r == src::OK && (reread || acts::totals().lastYear != y - 1)) r = src::syncLastYear(y - 1, app::kindsOf(i));
  syncing = loadingShown = false;

  R.lastResult = r;
  if (r == src::OK) {
    if (full) {
      R.lastFull = now;
      prefs.putUInt(key("fullAt", i), (uint32_t)time(nullptr));
    }
    R.lastRecent = now;
    R.lastSyncAt = now;
    R.syncedOnce = true;
    R.wantFull = R.wantRecent = false;
    snap();
    if (hadData && prevYear == y) checkEvents(i, prevRuns, prevMi);
  } else if (r == src::AUTH) {
    R.needRelink = true;
  } else {
    R.backoffUntil = now + (r == src::RATE ? 60UL : 5UL) * 60 * 1000;
  }
  if (settingsOpen) {  // say what happened, otherwise a transient failure looks like the tap did nothing
    if (r == src::OK) snprintf(setStatusBuf, sizeof setStatusBuf, "Miles up to date.");
    else snprintf(setStatusBuf, sizeof setStatusBuf, "Sync failed (%s) - tap UPDATE MILES to retry.",
                  r == src::AUTH ? "relink watch" : r == src::RATE ? "rate limited" : r == src::NET ? "network" : "config");
  }
  dirty = true;
}

void maybeSync() {
  for (int i = 0; i < app::runners(); i++) maybeSync(i);
}

uint32_t otaLast = 0;
bool otaChecked = false, wantOta = false;
String otaStatus;

// ---- On-screen settings ----------------------------------------------------------
int setN = 0;
void sRow(int id, ui::RowKind k, const char* label, const char* val = "", bool on = false, const char* hint = "",
          bool danger = false) {
  setIds[setN] = id;
  char* v = setVals[setN];
  strncpy(v, val, sizeof setVals[0] - 1);
  v[sizeof setVals[0] - 1] = 0;
  char* l = setLbls[setN];
  strncpy(l, label, sizeof setLbls[0] - 1);
  l[sizeof setLbls[0] - 1] = 0;
  ui::SetRow& r = setRows[setN];
  r.id = id;
  r.kind = k;
  r.label = l;
  r.value = v;
  r.on = on;
  r.hint = hint;
  r.danger = danger;
  setN++;
}

const char* kindsText(uint8_t k) { return k == 2 ? "WALKS" : k == 3 ? "ALL" : "RUNS"; }

int tzPick() {  // position among the labeled TZ_TABLE entries of the chosen zone
  int i = 0;
  for (const TzEntry& z : TZ_TABLE)
    if (z.label) {
      if (app::cfg.tz == z.posix) return i;
      i++;
    }
  return -1;
}

void tzStep(int dir) {
  int n = 0;
  for (const TzEntry& z : TZ_TABLE)
    if (z.label) n++;
  int i = (tzPick() + dir + n) % n, j = 0;
  for (const TzEntry& z : TZ_TABLE)
    if (z.label && j++ == i) {
      app::cfg.tz = z.posix;
      app::cfg.tzManual = true;
      app::applyTz();
      for (int r = 0; r < app::runners(); r++) app::requestSync(true, r);
      break;
    }
}

const char* tzLabel() {
  for (const TzEntry& z : TZ_TABLE)
    if (z.label && app::cfg.tz == z.posix) return z.label;
  return app::cfg.tz.c_str();
}

void openEntry(int id, const char* cur) {
  entryField = id;
  entryBuf = cur;
  ui::okLabel("SAVE");
  ui::fieldHint(id == S_PLACE || id == S_PLACE2 ? "ZIP code or town" : "Name for the screen");
  kbLayer = id == S_NAME ? 0 : 2;
  entryOpen = true;
}

void setApply(int id, int dir) {  // dir: -1 left/minus, +1 right/plus, 0 the row itself
  Settings& c = app::cfg;
  bool save = true;
  switch (id) {
    case S_PICK: setRunner = dir > 0 ? 1 : 0; break;
    case S_GOAL: {
      float& g = app::goalOf(setRunner);
      if (g <= 0) g = dir > 0 ? 50 : 0;
      else g = max(0.0f, g + dir * 25);
      break;
    }
    case S_KINDS:
      app::kindsOf(setRunner) = (uint8_t)(((int)app::kindsOf(setRunner) - 1 + dir + 3) % 3 + 1);
      app::requestSync(true, setRunner);
      break;
    case S_NAME: openEntry(id, app::nameOf(setRunner).c_str()); break;
    case S_LINK: scanWhat = 0; scanOpen = true; break;
    case S_DUO:
      c.duo = !c.duo;
      if (!c.duo) setRunner = 0;
      else snprintf(setStatusBuf, sizeof setStatusBuf, "Now link runner 2's watch: GOAL tab, Link a watch");
      break;
    case S_SHARED: c.sharedGoal = max(0.0f, c.sharedGoal + dir * 50); break;
    case S_THEME:
    case S_THEME2: {
      uint8_t& t = app::themeOf(id == S_THEME2 ? 1 : (c.duo ? 0 : setRunner));
      t = (uint8_t)((t + dir + ui::themeCount()) % ui::themeCount());
      ui::setTheme(c.duo ? t : c.theme);
      break;
    }
    case S_BRIGHT: c.bright = constrain((int)c.bright + dir * 13, 20, 255); break;
    case S_ADIM: c.autoDim = !c.autoDim; break;
    case S_NIGHT: c.nightClock = !c.nightClock; break;
    case S_PHOTO: scanWhat = 1; scanOpen = true; break;
    case S_LEDON: c.led = c.led == 2 ? 1 : 2; break;
    case S_LEDFX: c.ledFx = (c.ledFx + dir + ledfx::EFFECT_N) % ledfx::EFFECT_N; break;
    case S_LEDN: c.ledCount = constrain((int)c.ledCount + dir, 1, ledfx::MAX_LEDS); break;
    case S_BUZZ: c.buzzFx = !c.buzzFx; break;
    case S_PLACE: openEntry(id, c.place.c_str()); break;
    case S_PLACE2: openEntry(id, c.place2.c_str()); break;
    case S_TZ: tzStep(dir); break;
    case S_WIFI:
      settingsOpen = false;
      wantPortal = true;
      save = false;
      break;
    case S_OTA:
      wantOta = true;
      snprintf(setStatusBuf, sizeof setStatusBuf, "Checking for an update...");
      break;
    case S_SYNC:
      app::requestSync(true, setRunner);
      snprintf(setStatusBuf, sizeof setStatusBuf, "Refreshing miles...");
      break;
    case S_PHONE: scanWhat = 2; scanOpen = true; break;
    case S_ERASE:
      if (setEraseArm) return factoryReset();
      setEraseArm = true;
      snprintf(setStatusBuf, sizeof setStatusBuf, "Tap ERASE again to wipe WiFi, links and settings.");
      save = false;
      break;
    default: break;
  }
  if (save) app::saveSettings();
}

void buildRows() {
  setN = 0;
  Settings& c = app::cfg;
  switch (setTab) {
    case T_GOAL: {
      if (c.duo) sRow(S_PICK, ui::ROW_CHOICE, "Editing", app::nameOf(setRunner).length() ? app::nameOf(setRunner).c_str() : setRunner ? "RUNNER 2" : "RUNNER 1");
      sRow(S_NAME, ui::ROW_TEXT, "Name on screen", app::nameOf(setRunner).length() ? app::nameOf(setRunner).c_str() : "");
      char v[24];
      const float g = app::goalOf(setRunner);
      if (g > 0) snprintf(v, sizeof v, "%d MI", (int)g);
      else strncpy(v, "BEAT LAST YEAR", sizeof v);
      sRow(S_GOAL, ui::ROW_STEP, "Yearly goal", v, false, "Blank = beat last year");
      sRow(S_KINDS, ui::ROW_CHOICE, "Count my", kindsText(app::kindsOf(setRunner)));
      sRow(S_LINK, ui::ROW_ACTION, c.duo && setRunner ? "Link runner 2's watch" : "Link a watch or app");
      break;
    }
    case T_RUN:
      sRow(S_DUO, ui::ROW_TOGGLE, "Two runners", "", c.duo, "Each links their own watch");
      if (c.duo) {
        char v[16];
        if (c.sharedGoal > 0) snprintf(v, sizeof v, "%d MI", (int)c.sharedGoal);
        else strncpy(v, "ADDED UP", sizeof v);
        sRow(S_SHARED, ui::ROW_STEP, "Shared goal", v, false, "Blank = your goals added up");
      }
      sRow(0, ui::ROW_LINE, "Tap the miles to see both runners together.");
      break;
    case T_SCR:
      if (c.duo) {
        char lbl[44];
        const char* n1 = app::nameOf(0).length() ? app::nameOf(0).c_str() : "runner 1";
        const char* n2 = app::nameOf(1).length() ? app::nameOf(1).c_str() : "runner 2";
        snprintf(lbl, sizeof lbl, "Colors, %s", n1);
        sRow(S_THEME, ui::ROW_CHOICE, lbl, ui::themeName(app::themeOf(0)));
        snprintf(lbl, sizeof lbl, "Colors, %s", n2);
        sRow(S_THEME2, ui::ROW_CHOICE, lbl, ui::themeName(app::themeOf(1)));
      } else sRow(S_THEME, ui::ROW_CHOICE, "Colors", ui::themeName(c.theme));
      { char v[12]; snprintf(v, sizeof v, "%d%%", c.bright * 100 / 255); sRow(S_BRIGHT, ui::ROW_STEP, "Brightness", v); }
      sRow(S_ADIM, ui::ROW_TOGGLE, "Dim in a dark room", "", c.autoDim);
      sRow(S_NIGHT, ui::ROW_TOGGLE, "Night clock", "", c.nightClock, "Dim clock instead of off");
      sRow(S_PHOTO, ui::ROW_ACTION, "Photo behind the miles");
      break;
    case T_LED:
      sRow(S_LEDON, ui::ROW_TOGGLE, "Lights always on", "", c.led == 2, "Off: glow 6 h on new miles");
      sRow(S_LEDFX, ui::ROW_CHOICE, "New-miles effect", ledfx::name(c.ledFx));
      { char v[12]; snprintf(v, sizeof v, "%d", c.ledCount); sRow(S_LEDN, ui::ROW_STEP, "Lights on the strip", v); }
      sRow(S_BUZZ, ui::ROW_TOGGLE, "Buzzer fanfare", "", c.buzzFx, "Beeps on goals & milestones");
      break;
    case T_WX:
      sRow(S_PLACE, ui::ROW_TEXT, c.duo ? "Runner 1 ZIP or town" : "ZIP or town", c.place.length() ? c.place.c_str() : "");
      if (c.duo) sRow(S_PLACE2, ui::ROW_TEXT, "Runner 2 ZIP or town", c.place2.length() ? c.place2.c_str() : "", false, "Blank: same as runner 1");
      sRow(S_TZ, ui::ROW_CHOICE, "Time zone", tzLabel(), false, "For the new-year reset");
      break;
    default:
      sRow(S_WIFI, ui::ROW_ACTION, "Change WiFi");
      sRow(S_SYNC, ui::ROW_ACTION, "Refresh miles now");
      sRow(S_OTA, ui::ROW_ACTION, "Check for update");
      sRow(S_PHONE, ui::ROW_ACTION, "Phone settings (QR)");
      sRow(S_ERASE, ui::ROW_ACTION, "Erase everything", "", false, "", true);
      break;
  }
  setCount = setN;
}

void drawSettings() {
  buildRows();
  ui::settings(lcd, SET_TABS, 6, setTab, setRows, setCount, setStatusBuf);
}

void drawScan() {
  String url = "http://" + app::ip();
  switch (scanWhat) {
    case 0:
      ui::scan(lcd, "Link a watch", (url + (setRunner ? "/link?r=1" : "/link")).c_str(),
               "Point your phone's camera at this code and pick your watch.",
               "Your phone needs to be on your home WiFi.", nullptr);
      break;
    case 1:
      ui::scan(lcd, "Add a photo", url.c_str(),
               "Open the settings page on your phone, tap Photo, and pick a picture.",
               "It shows faintly behind the miles.", LittleFS.exists("/photo.jpg") ? "REMOVE PHOTO" : nullptr);
      break;
    default:
      ui::scan(lcd, "Phone settings", url.c_str(), "Scan to open this tracker's settings on your phone.",
               "Your phone needs to be on your home WiFi.", nullptr);
      break;
  }
}

void settingsTap() {
  infoSince = millis();
  if (touchX >= 800 - 30 - 110 && touchY <= 72) {  // DONE
    settingsOpen = false;
    dirty = true;
    return;
  }
  const int tab = ui::settingsTabAt(touchX, touchY);
  if (tab >= 0 && tab < 6) {
    setTab = tab;
    setEraseArm = false;
    setStatusBuf[0] = 0;
    dirty = true;
    return;
  }
  const int h = ui::settingsHit(touchX, touchY, setCount);
  if (h < 0) return;
  const int row = h / 2;
  const ui::RowKind k = setRows[row].kind;
  int dir = 0;
  if (k == ui::ROW_STEP || k == ui::ROW_CHOICE) dir = h % 2 ? 1 : -1;
  else if (k == ui::ROW_TOGGLE) dir = 1;
  setApply(setIds[row], dir);
  dirty = true;
}

void scanTap() {
  infoSince = millis();
  if (scanWhat == 1 && ui::scanHit(touchX, touchY) == 1) {  // REMOVE PHOTO
    LittleFS.remove("/photo.jpg");
    app::photoChanged();
  }
  scanOpen = false;
  dirty = true;
}

void entryTap() {
  infoSince = millis();
  const int k = ui::wifiKeyHit(touchX, touchY, kbLayer);
  keyCode = ui::KB_NONE;
  if (k == ui::KB_NONE) return;
  if (k == ui::KB_BACK) {
    entryOpen = false;
    dirty = true;
    return;
  }
  if (k == ui::KB_OK) {
    entryBuf.trim();
    if (entryField == S_NAME) app::nameOf(setRunner) = entryBuf;
    else if (entryField == S_PLACE) {
      if (entryBuf != app::cfg.place) {
        app::cfg.place = entryBuf;
        extras::locationChanged(0);
      }
    } else if (entryField == S_PLACE2) {
      if (entryBuf != app::cfg.place2) {
        app::cfg.place2 = entryBuf;
        extras::locationChanged(1);
      }
    }
    app::saveSettings();
    entryOpen = false;
    dirty = true;
    return;
  }
  const int was = kbLayer;
  if (k == ui::KB_SHIFT) kbLayer = kbLayer < 2 ? kbLayer ^ 1 : kbLayer == 2 ? 3 : 2;
  else if (k == ui::KB_SYM) kbLayer = kbLayer < 2 ? 2 : 0;
  else if (k == ui::KB_DEL) entryBuf.remove(entryBuf.length() ? entryBuf.length() - 1 : 0);
  else if (entryBuf.length() < 40) {
    entryBuf += (char)k;
    if (kbLayer == 1) kbLayer = 0;
  }
  lcd.startWrite();
  if (kbLayer != was) ui::wifiKeyboard(lcd, kbLayer);
  else ui::wifiKeyFlash(lcd, touchX, touchY, kbLayer, false);
  ui::wifiPasswordField(lcd, entryBuf.c_str());
  lcd.endWrite();
}

void otaProgress(int pct) {
  char b[32];
  snprintf(b, sizeof b, "Downloading... %d%%", pct);
  ui::message(lcd, "Updating", b, "Keep the tracker plugged in.");
}

void maybeOta() {
  uint32_t now = millis();
  if (now - bootMs > HEALTHY_MS) ota::markHealthy();
  if (!netUp || portalActive || !ota::enabled()) return;
  bool due = wantOta || (!otaChecked && now - bootMs > OTA_FIRST_MS) || (otaChecked && now - otaLast > OTA_EVERY_MS);
  if (!due || shown == Screen::Settings || shown == Screen::Scan || shown == Screen::Entry) return;
  wantOta = false;
  otaChecked = true;
  otaLast = now;
  lcd.startWrite();
  otaStatus = ota::check(otaProgress);  // restarts on success
  lcd.endWrite();
  dirty = true;
}

Screen baseScreen() {
  if (joining) return Screen::Joining;
  if (portalActive)
    return setupView == SetupView::Pass ? Screen::WifiPass : setupView == SetupView::Phone ? Screen::WifiPhone : Screen::WifiList;
  bool showData = anyData();
  if (showData && wxOpen) return Screen::Weather;
  if (showData && settingsOpen)
    return entryOpen ? Screen::Entry : scanOpen ? Screen::Scan : Screen::Settings;
  if (showData && extras::night() && timeValid()) return Screen::Night;
  if (showData) return Screen::Main;
  if (!netUp) return (everConnected || millis() - bootMs > 30000) ? Screen::WifiRetry : Screen::Connecting;
  if (!timeValid()) return Screen::Clock;
  return Screen::Link;
}

void draw(Screen s) {
  String ip = app::ip();
  lcd.startWrite();
  ui::confettiReset();
  switch (s) {
    case Screen::Weather: {
      const int wr = wxRunner;
      const extras::Weather& w = extras::weather(wr);
      ui::WxDetail wd;
      wd.valid = w.valid;
      wd.temp = w.temp;
      wd.wind = w.wind;
      wd.desc = extras::describe(w.code);
      snprintf(wd.place, sizeof wd.place, "%s", wr == 1 && app::cfg.placeName2.length() ? app::cfg.placeName2.c_str() : app::cfg.placeName.c_str());
      wd.alert = w.alert;
      snprintf(wd.alertText, sizeof wd.alertText, "%s", w.alertText);
      wd.ndays = w.ndays;
      for (int k = 0; k < w.ndays && k < 10; k++) {
        wd.days[k].valid = true;
        wd.days[k].hi = w.days[k].hi;
        wd.days[k].lo = w.days[k].lo;
        wd.days[k].rain = w.days[k].rain;
        wd.days[k].desc = extras::describe(w.days[k].code);
        snprintf(wd.days[k].name, sizeof wd.days[k].name, "%s", w.days[k].name);
      }
      wd.nhours = w.nhours;
      for (int k = 0; k < w.nhours && k < 24; k++) {
        wd.hours[k].temp = w.hours[k].temp;
        wd.hours[k].rain = w.hours[k].rain;
        snprintf(wd.hours[k].lbl, sizeof wd.hours[k].lbl, "%s", w.hours[k].lbl);
      }
      ui::weather(lcd, wd, wxTabHourly);
      break;
    }
    case Screen::Main:
      if (duoShown()) {
        if (soloRunner >= 0) ui::main(lcd, app::uiData(soloRunner));
        else ui::duo(lcd, app::uiData(0), app::uiData(1));
      } else ui::main(lcd, app::uiData(0));
      break;
    case Screen::Together: ui::together(lcd, app::uiData(0), app::uiData(1), app::cfg.sharedGoal); break;
    case Screen::Night: {
      UiData r[2] = {app::uiData(0), app::uiData(1)};
      time_t t = time(nullptr);
      tm l;
      localtime_r(&t, &l);
      char hm[8], date[40];
      snprintf(hm, sizeof hm, "%d:%02d", l.tm_hour % 12 ? l.tm_hour % 12 : 12, l.tm_min);
      strftime(date, sizeof date, "%A, %B %e", &l);
      for (char* p = date; *p; p++) *p = toupper(*p);
      ui::night(lcd, r, duoShown() ? 2 : 1, hm, l.tm_hour < 12 ? "AM" : "PM", date);
      break;
    }
    case Screen::Settings: drawSettings(); break;
    case Screen::Scan: drawScan(); break;
    case Screen::Entry: ui::textEntry(lcd, entryField == S_PLACE ? "Your ZIP or town" : entryField == S_PLACE2 ? "Runner 2 ZIP or town" : "Name on the screen", entryBuf.c_str(), kbLayer); break;
    case Screen::Link: ui::linkStrava(lcd, ("http://" + ip + "/link").c_str(), ip.c_str(), run[0].needRelink); break;
    case Screen::WifiRetry: ui::wifiRetry(lcd, WiFi.SSID().c_str()); break;
    case Screen::Connecting: ui::message(lcd, "Connecting...", "Joining your WiFi.", nullptr); break;
    case Screen::Clock: ui::message(lcd, "Connected!", "Setting the clock...", nullptr); break;
    case Screen::WifiList: ui::wifiList(lcd, nets.data(), nets.size(), netFirst, scanning, listErr.c_str()); break;
    case Screen::WifiPass: ui::wifiPassword(lcd, pickSsid.c_str(), pickPass.c_str(), kbLayer, passErr.c_str()); break;
    case Screen::WifiPhone: ui::wifiPhone(lcd, AP_NAME, wifiFailed); break;
    case Screen::Joining: ui::message(lcd, "Connecting...", ("Joining " + pickSsid + ".").c_str(), "This takes about 20 seconds."); break;
    case Screen::NotConfigured:
      ui::message(lcd, "Almost ready", "This tracker is missing its Strava keys.", "Contact DS3design to finish setup.");
      break;
    case Screen::None: break;
  }
  lcd.endWrite();
  lgfx_rgb_present();  // swap scanout to the just-rendered buffer at the next vsync: no flash, no tearing
  shown = s;
  dirty = false;
}

void onTap() {
  switch (shown) {
    case Screen::Main:
      if (!netUp && millis() - bootMs > 60000) {
        wantPortal = true;  // no WiFi for a while: let them pick a new network
      } else if (duoShown()) {  // two runners: taps cycle runner 1 -> runner 2 -> settings -> both
        if (soloRunner >= 0 && touchY >= 384 && touchY <= 472 && touchX >= 470 && touchX <= 770) {  // forecast card in the fullscreen view
          wxOpen = true;
          wxRunner = soloRunner >= 0 ? soloRunner : 0;
          wxTabHourly = false;
          infoSince = millis();
          break;
        }
        if (++soloRunner > 1) {
          soloRunner = -1;
          settingsOpen = true;
          setTab = T_GOAL;
          setEraseArm = false;
          setStatusBuf[0] = 0;
        }
        infoSince = millis();
      } else if (touchY >= 384 && touchY <= 472 && touchX >= 470 && touchX <= 770) {  // forecast card: full weather
        wxOpen = true;
        wxRunner = 0;
        wxTabHourly = false;
        infoSince = millis();
      } else {
        settingsOpen = true;
        setTab = T_GOAL;
        setEraseArm = false;
        setStatusBuf[0] = 0;
        infoSince = millis();
      }
      break;
    case Screen::Weather:
      if (ui::weatherTabHit(touchX, touchY, wxTabHourly)) infoSince = millis();
      else wxOpen = false;
      break;
    case Screen::Together:
      settingsOpen = true;
      infoSince = millis();
      break;
    case Screen::Settings: settingsTap(); break;
    case Screen::Scan: scanTap(); break;
    case Screen::Entry: entryTap(); break;
    case Screen::WifiRetry: wantPortal = true; break;
    case Screen::WifiList:
    case Screen::WifiPass:
    case Screen::WifiPhone: setupTap(); return;
    default: break;
  }
  dirty = true;
}

void handleTouch() {
  uint32_t now = millis();
  if (touched()) {
    lastTouch = now;
    if (!pressed) {
      pressed = true;
      pressStart = now;
      pressX = touchX;
      pressY = touchY;
      lgfx::touch_point_t raw;
      lcd.getTouchRaw(&raw, 1);
      Serial.printf("touch down x=%d y=%d raw=%d,%d\n", (int)touchX, (int)touchY, raw.x, raw.y);
      swallowTap = extras::screenOff() || extras::night();  // first touch in a dark room only wakes the screen
      extras::wake();
      extras::dismiss();
      applyBacklight();
    }
    if ((shown == Screen::WifiPass || shown == Screen::Entry) && !swallowTap) trackKey();
    uint32_t held = now - pressStart;
    if (held >= HOLD_RESET_MS) factoryReset();
    if (held >= HOLD_SHOW_MS) {
      int left = (HOLD_RESET_MS - held + 999) / 1000;
      if (left != holdShown) {
        holdShown = left;
        ui::resetHold(lcd, left);
      }
    }
    return;
  }
  if (pressed && now - lastTouch > 80) {  // touch can drop out briefly mid-press; wait before calling it a release
    pressed = false;
    uint32_t held = lastTouch - pressStart;
    Serial.printf("touch up held=%u ms\n", (unsigned)held);
    if (holdShown >= 0) {
      holdShown = -1;
      shown = Screen::None;  // force a redraw, even of the WiFi setup screen
      dirty = true;
    } else if (!swallowTap && shown == Screen::Main && duoShown() && abs(touchX - pressX) >= 100 && abs(touchX - pressX) > 2 * abs(touchY - pressY)) {
      // horizontal swipe: flip which runner is fullscreen; never opens settings
      soloRunner = touchX < pressX ? 1 : 0;
      settingsOpen = false;
      infoSince = millis();
      dirty = true;
    } else if (!swallowTap && shown == Screen::Main && pressY - touchY >= 100 && pressY - touchY > 2 * abs(touchX - pressX)) {
      // vertical swipe up: open the full weather page for the runner on the side where the swipe started
      wxOpen = true;
      wxRunner = duoShown() ? (pressX >= 400 ? 1 : 0) : 0;
      wxTabHourly = false;
      settingsOpen = false;
      infoSince = millis();
      dirty = true;
    } else if (held < TAP_MAX_MS && !swallowTap) {
      onTap();
    }
  }
}

// Runs between web requests during a sync, so touch, the light and the screen keep working.
void syncPump() {
  if (!syncing) return;
  static int prevHold = -1;
  static uint32_t logAt = 0;
  if (millis() - logAt > 2000) {
    logAt = millis();
    Serial.printf("sync pump screen=%d\n", (int)shown);
  }
  handleTouch();
  extras::loop(false);
  applyBacklight();
  const int was = prevHold;
  prevHold = holdShown;
  if (holdShown >= 0) return;
  if (loadingShown) {
    if (was >= 0) drawLoading();
    return;
  }
  Screen want = baseScreen();
  if (want != shown || dirty) draw(want);
}

}  // namespace

void src::reportProgress(int year, int month) {  // called mid-sync; repaint the loading screen with the month being read
  if (!loadingShown) return;
  static const char* names[] = {"", "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
  char line[48];
  snprintf(line, sizeof line, "Reading %s %d...", month >= 1 && month <= 12 ? names[month] : "", year);
  ui::message(lcd, "Loading your miles...", line, "This can take a minute.");
  lgfx_rgb_present();
}

namespace app {

Settings cfg;

void saveSettings() {
  prefs.putString("name", cfg.name);
  prefs.putString("tz", cfg.tz);
  prefs.putBool("tzm", cfg.tzManual);
  prefs.putFloat("goal", cfg.goalMi);
  prefs.putUChar("bright", cfg.bright);
  prefs.putUChar("kinds", cfg.kinds);
  prefs.putUChar("theme", cfg.theme);
  prefs.putUChar("theme2", cfg.theme2);
  prefs.putBool("adim", cfg.autoDim);
  prefs.putUChar("led", cfg.led);
  prefs.putString("place", cfg.place);
  prefs.putString("placeN", cfg.placeName);
  prefs.putFloat("lat", cfg.lat);
  prefs.putFloat("lon", cfg.lon);
  prefs.putString("place2", cfg.place2);
  prefs.putString("placeN2", cfg.placeName2);
  prefs.putFloat("lat2", cfg.lat2);
  prefs.putFloat("lon2", cfg.lon2);
  prefs.putBool("duo", cfg.duo);
  prefs.putString("name1", cfg.name2);
  prefs.putFloat("goal1", cfg.goalMi2);
  prefs.putUChar("kinds1", cfg.kinds2);
  prefs.putFloat("shared", cfg.sharedGoal);
  prefs.putBool("nightclk", cfg.nightClock);
  prefs.putUChar("ledfx", cfg.ledFx);
  prefs.putUChar("ledn", cfg.ledCount);
  prefs.putBool("buzzfx", cfg.buzzFx);
  applyBacklight();
  dirty = true;
}

void applyTz() {
  setenv("TZ", cfg.tz.c_str(), 1);
  tzset();
  for (Runner& r : run) r.wantFull = true, r.bootSync = false;
}

void requestSync(bool full, int runner) {
  Runner& r = run[runner < 0 ? src::current() : runner];
  if (full) r.wantFull = r.reloadAll = true, r.bootSync = false;
  for (Runner& x : run) x.wantRecent = true, x.backoffUntil = 0;
  dirty = true;
}

void refresh() { dirty = true; }
void requestPortal() { wantPortal = true; }
void requestReset() { wantReset = true; }

void onLinked() {
  Runner& r = run[src::current()];
  r.bootSync = r.needRelink = false;
  r.wantFull = true;
  r.backoffUntil = 0;
  r.syncedOnce = false;
  snap();
  settingsOpen = false;
  dirty = true;
}

void onPushed() {
  Runner& r = run[src::current()];
  r.lastSyncAt = millis();
  r.syncedOnce = true;
  r.lastResult = src::OK;
  r.needRelink = false;
  snap();
  dirty = true;
}

float carryInMi() { return prefs.getFloat(key("carryMi", src::current()), 0); }

void setCarryInMi(float mi) {
  if (mi < 0 || mi > 20000) return;
  prefs.putFloat(key("carryMi", src::current()), mi);
  if (timeValid()) acts::setCarryIn(localYear(), mi * 1609.344f);
  dirty = true;
}

String ip() { return WiFi.localIP().toString(); }

void requestUpdate() { wantOta = true; }
void photoChanged() {
  loadPhoto();
  dirty = true;
}
String updateStatus() { return otaStatus; }

uint32_t lastSyncAgoS() {
  const Runner& r = run[src::current()];
  return r.syncedOnce ? (millis() - r.lastSyncAt) / 1000 : UINT32_MAX;
}

int runners() { return cfg.duo ? 2 : 1; }
uint8_t& themeOf(int i) { return i ? cfg.theme2 : cfg.theme; }
String& nameOf(int i) { return i ? cfg.name2 : cfg.name; }
float& goalOf(int i) { return i ? cfg.goalMi2 : cfg.goalMi; }
uint8_t& kindsOf(int i) { return i ? cfg.kinds2 : cfg.kinds; }

UiData uiData() { return uiData(src::current()); }

UiData uiData(int i) {
  const Runner& R = run[i];
  const acts::Totals& t = R.tot;
  UiData d;
  String n = nameOf(i).length() ? nameOf(i) : R.athlete;
  strlcpy(d.athlete, n.c_str(), sizeof d.athlete);
  d.year = timeValid() ? localYear() : (t.year ? t.year : 2026);
  bool current = t.year == d.year;
  d.ytd_m = current ? t.meters : 0;
  d.ytd_runs = current ? t.runs : 0;
  if (current) d.last = t.last;
  d.kinds = kindsOf(i);
  d.last_year = d.year - 1;
  d.last_year_mi = t.lastYear == d.year - 1 ? t.lastYearMeters / 1609.344f : 0;
  if (goalOf(i) > 0) {
    d.goal_mi = goalOf(i);
    d.goal_auto = false;
  } else {
    // "Beat last year": the goal is exactly last year's miles.
    d.goal_mi = d.last_year_mi;
    d.goal_auto = true;
  }
  const extras::Weather& w = extras::weather(i);
  d.wx_valid = w.valid;
  d.wx_temp = w.temp;
  d.wx_rain = w.rain;
  d.wx_desc = extras::describe(w.code);
  d.wx_alert = w.alert;
  snprintf(d.wx_alertText, sizeof d.wx_alertText, "%s", w.alertText);
  const int32_t day = timeValid() ? localNow() / 86400 : R.statDay;
  if (day == R.statDay) {
    d.today_m = R.todayM, d.week_m = R.weekM, d.month_m = R.monthM;
  } else {  // a new day since this runner was last counted: start from zero where the period rolled over
    const bool newWeek = (day + 3) % 7 < (R.statDay + 3) % 7 || day - R.statDay >= 7;
    time_t tn = time(nullptr);
    tm l;
    localtime_r(&tn, &l);
    d.week_m = newWeek ? 0 : R.weekM;
    d.month_m = acts::daysFromCivil(l.tm_year + 1900, l.tm_mon + 1, 1) > R.statDay ? 0 : R.monthM;
  }
  if (w.valid && timeValid()) {
    time_t tn = time(nullptr);
    for (int k = 0; k < w.ndays && k < 3; k++) {
      DayFc& f = d.fc[k];
      f.valid = true;
      f.hi = w.days[k].hi, f.lo = w.days[k].lo, f.rain = w.days[k].rain;
      f.desc = extras::describe(w.days[k].code);
      time_t td = tn + k * 86400;
      tm l;
      localtime_r(&td, &l);
      if (k == 0) strcpy(f.name, "TODAY");
      else strftime(f.name, sizeof f.name, "%a", &l);
      for (char* p = f.name; *p; p++) *p = toupper(*p);
    }
  }
  d.wifi_ok = netUp;
  d.sync_error = R.lastResult != src::OK || R.needRelink;
  d.source = R.kind == src::GOOGLE ? "FITBIT" : R.kind == src::APPLE ? "APPLE" : R.kind == src::POLAR ? "POLAR" : R.kind == src::GARMIN ? "GARMIN" : "STRAVA";
  d.theme = themeOf(i);
  d.totals_only = R.kind == src::APPLE;
  return d;
}

}  // namespace app

void setup() {
  Serial.begin(115200);
  bootMs = millis();
  board::detect();
  Serial.printf("CrowPanel %s\n", board::versionName());
  lcd.init();
  {
    uint8_t r[7] = {0};
    bool ok = board::i2cRead(0x51, 0x02, r, 7);
    Serial.printf("rtc lgfx read ok=%d: %02x %02x %02x %02x %02x %02x %02x\n", ok, r[0], r[1], r[2], r[3], r[4], r[5], r[6]);
    uint8_t v = 100;
    Serial.printf("stc8 lgfx write ok=%d\n", board::i2cWrite(0x30, &v, 1));
  }

  lcd.setRotation(0);
  lcd.setBrightness(0);
#ifdef CP7_FREEZE_TEST
  {
    lcd.setBrightness(120);
    const uint16_t cols[8] = {TFT_RED, TFT_GREEN, TFT_BLUE, TFT_WHITE, TFT_YELLOW, TFT_MAGENTA, TFT_CYAN, TFT_BLACK};
    lcd.startWrite();
    for (int b = 0; b < 8; b++) lcd.fillRect(b * 100, 0, 100, 480, cols[b]);
    for (int y = 40; y < 480; y += 80) lcd.fillRect(0, y, 800, 4, TFT_WHITE);
    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    lcd.setTextSize(2);
    lcd.drawString("STATIC TEST PATTERN 0123456789", 40, 120);
    lcd.endWrite();
    Serial.println("FREEZE TEST: pattern drawn, halting");
    while (1) delay(1000);
  }
#endif
  lcd.fillScreen(TFT_BLACK);
  lcd.fillRect(0, 0, 2, 1, TFT_RED);  // confetti needs to read the screen back
  lcd.fillRect(0, 0, 2, 1, TFT_BLACK);
  ui::init();

  ota::begin();
  net::setPump(syncPump);
  prefs.begin("app", false);
  loadSettings();
  extras::begin();
  clockchip::begin();  // time from the clock chip, so the miles and new-year reset don't wait for WiFi
  setenv("TZ", app::cfg.tz.c_str(), 1);
  tzset();
  if (!LittleFS.begin(false)) Serial.println("LittleFS mount failed; skipping intro");
  // SD uses GPIO4/5/6/8, which the V3 board wired to LCD data lines — scanning there would blank the display.
  if (board::version() == board::V1) sdScan();
  if (!sdPhotos.empty() && sdSlideNext()) {
    // slideshow replaces the uploaded photo
  } else loadPhoto();
  src::begin();
  snap();
  src::use(1);
  snap();
  src::use(0);

  WiFi.mode(WIFI_STA);
  WiFi.setHostname("nextmile");
  WiFi.setAutoReconnect(true);
  const bool haveWifi = wm.getWiFiIsSaved();
  wifiSaved = haveWifi;
  if (haveWifi) WiFi.begin();  // connects in the background while the intro plays
  wifiTryAt = millis();

  playIntro();
  splash();

  if (!haveWifi) wantPortal = true;
  draw(baseScreen());
  applyBacklight();
}

void loop() {
  if (wantReset) factoryReset();
  if (wantPortal) startPortal();

  if (!sdPhotos.empty() && millis() - slideAt > SLIDE_MS && shown == Screen::Main) {
    slideAt = millis();
    if (sdSlideNext()) dirty = true;
  }

  pollScan();
  if (joining) checkJoin();

  if (portalActive) {
    wm.process();
    if (!wm.getConfigPortalActive()) portalActive = false;
    if (wifiTrying) {  // a password was submitted on the phone and the join attempt just finished
      wifiTrying = false;
      if (portalActive && WiFi.status() != WL_CONNECTED) {
        wifiFailed = true;
        shown = Screen::None;
      }
    }
    if (WiFi.status() == WL_CONNECTED && !portalActive) dirty = true;
  }

  // Routers often refuse the first join right after a restart, and the ESP32 doesn't retry that on its own.
  if (!portalActive && wifiSaved && !joining) {
    const wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) wifiTryAt = millis();  // after a drop, give the ESP32's own reconnect 20 s first
    const uint32_t since = millis() - wifiTryAt;
    if (st != WL_CONNECTED && (st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL ? since > 4000 : since > 20000)) {
      Serial.printf("wifi retry (status %d)\n", (int)st);
      WiFi.disconnect();
      WiFi.begin();
      wifiTryAt = millis();
    }
    // Saved network unreachable since boot: after 45 s open setup on its own
    // instead of sitting on the retry screen until someone taps it.
    if (st != WL_CONNECTED && !everConnected && millis() - bootMs > 45000) wantPortal = true;
  }

  const bool up = WiFi.status() == WL_CONNECTED;
  if (!portalActive) {
    if (up && !netUp) onNetUp();
    if (!up && netUp) {
      netUp = false;
      dirty = true;
    }
  }

  web::loop();
  static uint32_t snapAt = 0;
  if (millis() - snapAt > 500) {  // the settings page may have just linked or changed the current runner
    snapAt = millis();
    snap();
  }
  maybeSync();
  extras::setSetup(shown != Screen::Main && shown != Screen::Together && shown != Screen::Night &&
                   shown != Screen::Settings && shown != Screen::Scan && shown != Screen::Entry && shown != Screen::None);
  extras::loop(netUp && !portalActive);
  updatePace();
  applyBacklight();
  maybeOta();

  static int shownMin = -1;  // night clock: redraw when the minute changes
  if (shown == Screen::Night && time(nullptr) / 60 != shownMin) shownMin = time(nullptr) / 60, dirty = true;

  if ((settingsOpen || soloRunner >= 0 || wxOpen) && millis() - infoSince > INFO_TIMEOUT_MS) {
    settingsOpen = false;
    wxOpen = false;
    soloRunner = -1;
    scanOpen = entryOpen = false;
    dirty = true;
  }

  if (Serial.available() && Serial.read() == 'C') extras::newRun();  // over USB: try out the new-miles celebration
  handleTouch();
  if (holdShown < 0) {
    Screen want = baseScreen();
    if (want != shown || (dirty && want != Screen::WifiList && want != Screen::WifiPass && want != Screen::WifiPhone)) draw(want);
    confetti();
  }
  delay(10);
}
