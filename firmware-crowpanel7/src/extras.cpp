#include "extras.h"

#include <ArduinoJson.h>
#include <math.h>

#include <driver/rmt.h>  // legacy IDF RMT driver, direct use — see stripInit/show below

#include "app.h"
#include "ledfx.h"
#include "board.h"
#include "net.h"
#include "ui.h"

namespace {

// CrowPanel 7": TSL2561 light sensor in the Grove I2C socket, a short 5V addressable LED strip on board::ledPin().
// The reading is "darkness" so the thresholds read like the CYD's LDR: higher = darker.
const uint32_t FIREWORKS_MS = 2UL * 60 * 1000;  // new miles open with fireworks, then the chosen effect
// Fixed strip: 6 LEDs, not user-configurable.
int stripLeds() { return 6; }
float stripMax() { return min(0.35f, 3.5f / stripLeds()) * (app::cfg.ledBright / 100.0f); }  // cap keeps USB power safe; setting scales within it
// Calibrated on the CrowPanel 7" with the GY-2561 at 16x gain: lit room reads
// ldr ~53 (ch0 ~6000), hand-covered ~720 (ch0 ~13), pitch dark 1000 (ch0 0).
// DARK_ON must sit below hand-covered (~713) so deliberately covering the sensor in a lit
// room reads as dark; it still requires near-lights-out light levels (ch0 <~ 24), far dimmer
// than any lamp-lit evening room. Hysteresis exits dark once the room brightens past ~450.
const int DIM_ON = 350, DIM_OFF = 200, DARK_ON = 650, DARK_OFF = 450;
// WS2812 strip, driven straight on the RMT peripheral. Adafruit_NeoPixel feeds the stream
// through a translator ISR with only 64 items of RMT RAM, but a 6-LED frame needs 144, so
// interrupts must refill mid-frame — and the RGB panel's memory traffic delays them, which
// corrupts bits for the downstream LEDs (first LEDs fine, far end scrambles). Here the whole
// frame is pre-encoded and loaded into 4 RMT memory blocks before transmission starts, so
// no interrupt is ever needed mid-frame.
const rmt_channel_t RMT_CH = RMT_CHANNEL_0;
bool rmtReady = false;
rmt_item32_t rmtBuf[ledfx::MAX_LEDS * 24 + 1];
const rmt_item32_t RMT_0 = {{{32, 1, 68, 0}}}, RMT_1 = {{{64, 1, 36, 0}}};  // 80 MHz clk (div 1): 400/850 ns, 800/450 ns

void stripInit(int pin) {
  rmt_config_t config = RMT_DEFAULT_CONFIG_TX((gpio_num_t)pin, RMT_CH);
  config.clk_div = 1;
  config.mem_block_num = 4;  // all 256 items: whole frame fits in RAM
  if (rmt_config(&config) != ESP_OK) return;
  if (rmt_driver_install(RMT_CH, 0, 0) != ESP_OK) return;
  rmtReady = true;
}
uint8_t tslAddr = 0;
// 30 s of sustained darkness before the clock appears (passing shadows don't flip it).
const uint32_t DARK_OFF_AFTER_MS = 30UL * 1000, WAKE_MS = 30UL * 1000;
const uint32_t WX_EVERY_MS = 30UL * 60 * 1000, WX_RETRY_MS = 10UL * 60 * 1000;
const uint32_t MILESTONE_MS = 60UL * 1000;

float lightAvg = 0;
bool lightInit = false, dim = false, dark = false;
uint32_t lastLight = 0, darkSince = 0, wakeUntil = 0;

uint32_t newRunAt = 0, milestoneAt = 0;
bool newRunOn = false, milestoneOn = false, ahead = false, setupMode = false;
uint32_t lastAccent = 0, previewUntil = 0;

uint32_t lastLed = 0;

extras::Weather wx[2];  // per runner; runner 2 falls back to runner 1 until their zip is set
uint32_t wxAt[2] = {};
bool wxTried[2] = {}, wantGeo[2] = {};
String wxStatus;

String& placeOf(int r) { return r ? app::cfg.place2 : app::cfg.place; }
String& placeNameOf(int r) { return r ? app::cfg.placeName2 : app::cfg.placeName; }
float& latOf(int r) { return r ? app::cfg.lat2 : app::cfg.lat; }
float& lonOf(int r) { return r ? app::cfg.lon2 : app::cfg.lon; }

ledfx::Px px[ledfx::MAX_LEDS];

float ditherErr[ledfx::MAX_LEDS][3];

void show() {
  if (!rmtReady) return;
  const int n = stripLeds();
  const float k = 255 * stripMax();
  // Temporal dithering: at the ~35% power cap only ~89 output levels exist, so
  // plain 8-bit quantization turns slow fades into visible stepping. Carrying
  // the rounding error forward per channel spreads it into high-frequency
  // toggling the eye averages out.
  auto ch = [&](float v, float& err) {
    float t = powf(v < 0 ? 0 : v > 1 ? 1 : v, 2.2f) * k + err;
    if (t < 0) t = 0;
    uint8_t out = (uint8_t)(t + 0.5f);
    err = t - out;
    if (err > 1) err = 1; else if (err < -1) err = -1;  // keep it bounded at long zero runs
    return out;
  };
  int idx = 0;
  for (int i = 0; i < n; i++) {  // wire order per pixel: G then R then B, MSB first
    uint32_t grb = (uint32_t)ch(px[i].g, ditherErr[i][1]) << 16 | ch(px[i].r, ditherErr[i][0]) << 8 | ch(px[i].b, ditherErr[i][2]);
    for (int bit = 23; bit >= 0; bit--) rmtBuf[idx++].val = (grb >> bit) & 1 ? RMT_1.val : RMT_0.val;
  }
  rmtBuf[idx].val = 0;  // terminator ends transmission
  rmt_write_items(RMT_CH, rmtBuf, idx + 1, true);  // wait for completion (~180 µs), next frame is 20 ms out
}

void ledWrite(uint32_t rgb, float level) {
  if (level < 0) level = 0;
  if (level > 1) level = 1;
  const ledfx::Px c = {((rgb >> 16) & 0xFF) / 255.0f * level, ((rgb >> 8) & 0xFF) / 255.0f * level, (rgb & 0xFF) / 255.0f * level};
  for (int i = 0; i < stripLeds(); i++) px[i] = c;
  show();
}

int lastFx = -1;
void effect(int e, bool busy = false) {
  if (e != lastFx) ledfx::reset(), lastFx = e;
  ledfx::step(px, stripLeds(), millis(), e, ui::accent(), busy);
  show();
}

// TSL2561 visible+IR channel, mapped so 0 = bright daylight and 1000 = pitch dark. -1 = no sensor.
int lastCh0 = -1;  // raw sensor channel, for heartbeat diagnostics
int tslDarkness() {
  if (!tslAddr) return -1;
  uint8_t d[2];
  if (!board::i2cRead(tslAddr, 0xAC, d, 2)) return -1;
  int ch0 = d[0] | d[1] << 8;  // 402 ms, 16x gain
  lastCh0 = ch0;
  float v = 1000 - 250 * log10f(1 + ch0);
  return v < 0 ? 0 : (int)v;
}

void readLight() {
  uint32_t now = millis();
  if (now - lastLight < 250) return;
  lastLight = now;
  int raw = tslDarkness();
  if (raw < 0) return;  // no sensor plugged in: never dim
  lightAvg = lightInit ? lightAvg * 0.9f + raw * 0.1f : raw;
  lightInit = true;
  if (!dim && lightAvg > DIM_ON) dim = true;
  if (dim && lightAvg < DIM_OFF) dim = false;
  bool wasDark = dark;
  if (!dark && lightAvg > DARK_ON) dark = true;
  if (dark && lightAvg < DARK_OFF) dark = false;
  if (dark && !wasDark) darkSince = now;
}

void ledLoop() {
  uint32_t now = millis();
  if (now - lastLed < 20) return;
  lastLed = now;
  static uint32_t boot0 = 0;  // intro/splash run before the first ledLoop call — measure the window from here, not power-on
  if (!boot0) boot0 = now;
  if (now - boot0 < 10000) return ledWrite(0xFF0000, 1.0f);  // boot self-test: solid red for 10 s so wiring faults are obvious
  const uint8_t mode = app::cfg.led;  // 0 off, 1 glow after new miles, 2 always on
  if (milestoneOn && now - milestoneAt > MILESTONE_MS) milestoneOn = false;
  if (newRunOn && now - newRunAt > extras::NEWRUN_MS) newRunOn = false;
  const uint32_t col = ui::accent();
  if (col != lastAccent) {
    if (lastAccent) previewUntil = now + 5000;  // show the new theme's colour
    lastAccent = col;
  }
  if ((int32_t)(previewUntil - now) > 0) return ledWrite(col, 1.0f);
  if (setupMode) return effect(ledfx::RAINBOW);
  if (mode == 0) return ledWrite(0, 0);
  if (milestoneOn) return effect(ledfx::FIREWORKS, true);
  if (newRunOn && now - newRunAt < FIREWORKS_MS) return effect(ledfx::FIREWORKS);
  if (newRunOn) return effect(app::cfg.ledFx);
  lastFx = -1;
  if (mode == 2) return ledWrite(col, ahead ? 1.0f : 0.6f);
  ledWrite(0, 0);
}

bool geocode(int r) {
  String q = placeOf(r);
  q.trim();
  if (q.length() < 2) {
    latOf(r) = lonOf(r) = 0;
    placeNameOf(r) = "";
    return true;
  }
  JsonDocument doc, filter;
  JsonObject f = filter["results"][0].to<JsonObject>();
  f["name"] = f["admin1"] = f["country_code"] = f["latitude"] = f["longitude"] = true;
  net::Req rq;
  rq.url = "https://geocoding-api.open-meteo.com/v1/search?count=1&language=en&format=json&name=" + net::urlEncode(q);
  bool digits = q.length() == 5 && strspn(q.c_str(), "0123456789") == 5;
  if (digits) rq.url += "&countryCode=US";
  rq.filter = &filter;
  int code = net::call(rq, doc);
  if (code != 200) {
    wxStatus = "Couldn't look up that place (" + String(code) + ")";
    return false;
  }
  JsonObject res = doc["results"][0];
  if (res.isNull()) {
    wxStatus = "Place not found: " + q;
    latOf(r) = lonOf(r) = 0;
    placeNameOf(r) = "";
    app::saveSettings();
    return true;
  }
  latOf(r) = res["latitude"] | 0.0f;
  lonOf(r) = res["longitude"] | 0.0f;
  String n = res["name"] | "";
  const char* a = res["admin1"] | "";
  if (*a) n += ", " + String(a);
  placeNameOf(r) = n;
  app::saveSettings();
  return true;
}

void fetchAlert(int r) {  // National Weather Service active alerts for the runner's point (US only)
  JsonDocument doc, filter;
  filter["features"][true]["properties"]["event"] = true;
  filter["features"][true]["properties"]["severity"] = true;
  net::Req q;
  char url[160];
  snprintf(url, sizeof url, "https://api.weather.gov/alerts/active?point=%.4f,%.4f", latOf(r), lonOf(r));
  q.url = url;
  q.filter = &filter;
  q.userAgent = "(Next Mile Tracker, nextmileapparel)";
  wx[r].alert = false;
  if (net::call(q, doc) != 200) return;
  for (JsonObject f : doc["features"].as<JsonArray>()) {
    const char* sev = f["properties"]["severity"] | "";
    if (strcmp(sev, "Extreme") && strcmp(sev, "Severe") && strcmp(sev, "Moderate")) continue;  // minor alerts stay quiet
    const char* ev = f["properties"]["event"] | "";
    if (!*ev) continue;
    snprintf(wx[r].alertText, sizeof wx[r].alertText, "%s", ev);
    for (char* p = wx[r].alertText; *p; p++) *p = toupper(*p);
    wx[r].alert = true;
    break;
  }
}

bool fetchWeather(int r) {
  JsonDocument doc, filter;
  filter["current"]["temperature_2m"] = filter["current"]["weather_code"] = filter["current"]["wind_speed_10m"] = true;
  filter["daily"]["temperature_2m_max"] = filter["daily"]["temperature_2m_min"] = true;
  filter["daily"]["precipitation_probability_max"] = filter["daily"]["weather_code"] = filter["daily"]["time"] = true;
  filter["hourly"]["temperature_2m"] = filter["hourly"]["precipitation_probability"] = filter["hourly"]["time"] = true;
  net::Req q;
  char url[360];
  snprintf(url, sizeof url,
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,weather_code,wind_speed_10m"
           "&daily=temperature_2m_max,temperature_2m_min,precipitation_probability_max,weather_code"
           "&hourly=temperature_2m,precipitation_probability"
           "&temperature_unit=fahrenheit&wind_speed_unit=mph&timezone=auto&forecast_days=10&forecast_hours=48",
           latOf(r), lonOf(r));
  q.url = url;
  q.filter = &filter;
  int code = net::call(q, doc);
  if (code != 200 || doc["current"].isNull()) {
    wxStatus = "Weather unavailable (" + String(code) + ")";
    return false;
  }
  wx[r].temp = lroundf(doc["current"]["temperature_2m"] | 0.0f);
  wx[r].code = doc["current"]["weather_code"] | 0;
  wx[r].wind = lroundf(doc["current"]["wind_speed_10m"] | 0.0f);
  wx[r].hi = lroundf(doc["daily"]["temperature_2m_max"][0] | 0.0f);
  wx[r].lo = lroundf(doc["daily"]["temperature_2m_min"][0] | 0.0f);
  wx[r].rain = doc["daily"]["precipitation_probability_max"][0] | 0;
  JsonObject dy = doc["daily"];
  wx[r].ndays = 0;
  for (int i = 0; i < 10 && !dy["temperature_2m_max"][i].isNull(); i++, wx[r].ndays++) {
    wx[r].days[i].hi = lroundf(dy["temperature_2m_max"][i] | 0.0f);
    wx[r].days[i].lo = lroundf(dy["temperature_2m_min"][i] | 0.0f);
    wx[r].days[i].rain = dy["precipitation_probability_max"][i] | 0;
    wx[r].days[i].code = dy["weather_code"][i] | 0;
    wx[r].days[i].name[0] = 0;
    if (i == 0) snprintf(wx[r].days[i].name, 8, "TODAY");
    else {
      const char* iso = dy["time"][i] | "";  // YYYY-MM-DD local
      struct tm tmv = {};
      if (strlen(iso) == 10) {
        tmv.tm_year = atoi(iso) - 1900; tmv.tm_mon = atoi(iso + 5) - 1; tmv.tm_mday = atoi(iso + 8);
        mktime(&tmv);
        strftime(wx[r].days[i].name, 8, "%a", &tmv);
        for (char* p = wx[r].days[i].name; *p; p++) *p = toupper(*p);
      }
    }
  }
  // Next 24 hours, starting at the current local hour.
  JsonObject hy = doc["hourly"];
  wx[r].nhours = 0;
  time_t nowt = time(nullptr);
  struct tm nowtm;
  localtime_r(&nowt, &nowtm);
  char cur[14];
  strftime(cur, sizeof cur, "%Y-%m-%dT%H", &nowtm);
  int start = -1;
  for (int i = 0; i < 48; i++) {
    const char* iso = hy["time"][i] | "";
    if (strncmp(iso, cur, 13) == 0) { start = i; break; }
  }
  if (start >= 0) {
    for (int i = 0; i < 24 && !hy["time"][start + i].isNull(); i++) {
      wx[r].hours[i].temp = lroundf(hy["temperature_2m"][start + i] | 0.0f);
      wx[r].hours[i].rain = hy["precipitation_probability"][start + i] | 0;
      const char* iso = hy["time"][start + i];  // ...THH:MM
      int hh = atoi(iso + 11);
      snprintf(wx[r].hours[i].lbl, 6, "%d%c", hh % 12 == 0 ? 12 : hh % 12, hh < 12 ? 'A' : 'P');
    }
    wx[r].nhours = 24;
    for (int i = 0; i < 24; i++) if (hy["time"][start + i].isNull()) { wx[r].nhours = i; break; }
  }
  wx[r].valid = true;
  wxStatus = "";
  fetchAlert(r);
  return true;
}

void weatherLoop(bool netUp) {
  if (!netUp) return;
  uint32_t now = millis();
  const int nrun = app::cfg.duo ? 2 : 1;
  bool fetched = false;
  for (int r = 0; r < nrun; r++) {
    if (wantGeo[r]) {
      wantGeo[r] = false;
      wx[r].valid = false;
      wxTried[r] = false;
      if (!geocode(r)) wantGeo[r] = true, wxTried[r] = true, wxAt[r] = now;
    }
    if (latOf(r) == 0 && lonOf(r) == 0) {
      wx[r].valid = false;
      continue;
    }
    const uint32_t every = wx[r].valid ? WX_EVERY_MS : WX_RETRY_MS;
    if (wxTried[r] && now - wxAt[r] < every) continue;
    wxTried[r] = true;
    wxAt[r] = now;
    fetchWeather(r);
    fetched = true;
  }
  if (fetched) app::refresh();
}

}  // namespace

namespace extras {

void begin() {
  for (uint8_t a : {0x39, 0x29, 0x49}) {  // TSL2561 address depends on its ADDR pin
    uint8_t on[2] = {0x80, 0x03}, timing[2] = {0x81, 0x12};  // 402 ms integration, 16x gain for indoor light
    if (board::i2cWrite(a, on, 2) && board::i2cWrite(a, timing, 2)) {
      tslAddr = a;
      break;
    }
  }
  Serial.printf("light sensor %s\n", tslAddr ? "found" : "not found");
  if (board::ledPin() >= 0) stripInit(board::ledPin());
  ledWrite(0, 0);
}

void loop(bool netUp) {
  readLight();
  ledLoop();
  buzzLoop();
  weatherLoop(netUp);
}

bool darkRoom() {
  uint32_t now = millis();
  return app::cfg.autoDim && dark && now - darkSince > DARK_OFF_AFTER_MS && (int32_t)(wakeUntil - now) <= 0;
}
bool screenOff() { return darkRoom() && !app::cfg.nightClock; }
bool night() { return darkRoom() && app::cfg.nightClock; }

uint8_t backlight() {
  const uint8_t b = app::cfg.bright;
  if (!app::cfg.autoDim) return b;
  if (screenOff()) return 0;
  if (night()) return max(6, b / 12);
  if (dim || dark) return max(8, b / 6);
  return b;
}

void wake() { wakeUntil = millis() + WAKE_MS; }
int lightRaw() { return (int)lightAvg; }
int lightCh0() { return lastCh0; }
bool dimmed() { return dim; }

void newRun(uint32_t ageMs) {
  newRunOn = true;
  newRunAt = millis() - ageMs;
}

bool celebrating() { return newRunOn && millis() - newRunAt < NEWRUN_MS; }

void fanfare();  // defined below

void milestone() {
  milestoneOn = true;
  milestoneAt = millis();
  newRun();
  if (app::cfg.buzzFx) fanfare();
}

// Buzzer fanfare: the passive buzzer is behind the STC8 controller at 0x30
// (byte 246 = on, 247 = off, fixed tone), so the "tune" is timed beeps.
// Non-blocking: stepped from loop(). Opt-in via the settings page.
const uint16_t FANFARE_MS[] = {90, 90, 90, 90, 180, 120, 90, 90, 400};  // on/off pairs, ends off
uint8_t fanfareStep = 0xFF;  // 0xFF = idle
uint32_t fanfareAt = 0;

void buzzLoop() {
  if (fanfareStep == 0xFF) return;
  uint32_t now = millis();
  if (now - fanfareAt < FANFARE_MS[fanfareStep]) return;
  fanfareAt = now;
  if (++fanfareStep >= sizeof(FANFARE_MS) / sizeof(FANFARE_MS[0])) {
    fanfareStep = 0xFF;
    uint8_t v = 247;
    board::i2cWrite(0x30, &v, 1);  // make sure it ends silent
    return;
  }
  uint8_t v = fanfareStep % 2 == 0 ? 246 : 247;
  board::i2cWrite(0x30, &v, 1);
}

void fanfare() {
  fanfareStep = 0;
  fanfareAt = millis();
  uint8_t v = 246;
  board::i2cWrite(0x30, &v, 1);
}

void dismiss() { milestoneOn = false; }
void setAhead(bool a) { ahead = a; }
void setSetup(bool on) { setupMode = on; }

const Weather& weather(int r) { return r == 1 && wx[1].valid ? wx[1] : wx[0]; }
void locationChanged(int r) { wantGeo[r ? 1 : 0] = true; }
String weatherStatus() { return wxStatus; }

const char* describe(int c) {
  if (c == 0 || c == 1) return "CLEAR";
  if (c == 2) return "PT CLOUDY";
  if (c == 3) return "CLOUDY";
  if (c == 45 || c == 48) return "FOG";
  if (c >= 51 && c <= 57) return "DRIZZLE";
  if ((c >= 61 && c <= 67) || (c >= 80 && c <= 82)) return "RAIN";
  if ((c >= 71 && c <= 77) || c == 85 || c == 86) return "SNOW";
  if (c >= 95) return "STORMS";
  return "";
}

}  // namespace extras
