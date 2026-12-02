#pragma once
// Light sensor auto-dim, theme-coloured RGB LED, and today's running weather.
#include <Arduino.h>

namespace extras {
struct Weather {
  bool valid = false;
  int temp = 0, hi = 0, lo = 0, rain = 0, wind = 0, code = 0;
  struct Day { int hi, lo, rain, code; char name[8] = ""; } days[10] = {};
  int ndays = 0;
  struct Hour { int temp, rain; char lbl[6] = ""; } hours[24] = {};
  int nhours = 0;
  bool alert = false;           // active NWS alert for the configured location
  char alertText[96] = "";     // e.g. "Winter Storm Warning"
};

void begin();
void loop(bool netUp);

// Backlight: target brightness for the screen right now (0 = off in a dark room).
uint8_t backlight();
bool screenOff();       // dark room, night clock off: screen off
bool night();           // dark room, night clock on: big dim clock
void wake();            // touch while dark: light the screen for a while
int lightRaw();         // smoothed sensor reading, for calibration on the settings page
int lightCh0();         // raw sensor channel 0, for diagnostics
bool dimmed();          // dim state, for diagnostics

// LED events
const uint32_t NEWRUN_MS = 6UL * 60 * 60 * 1000;  // how long new miles are celebrated
void newRun(uint32_t ageMs = 0);  // ageMs: how long ago the miles came in (resuming after a restart)
void milestone();
void buzzLoop();  // steps the opt-in buzzer fanfare
bool celebrating();     // within NEWRUN_MS of new miles
void dismiss();         // touch stops the milestone flashing
void setAhead(bool ahead);
void setSetup(bool on);  // rainbow while the tracker is being set up

// Weather
const Weather& weather(int r = 0);  // runner 2 falls back to runner 1's weather until their own zip is set
const char* describe(int code);
void locationChanged(int r = 0); // re-geocode that runner's place
String weatherStatus();
}
