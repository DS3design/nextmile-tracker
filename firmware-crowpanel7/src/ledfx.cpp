#include "ledfx.h"

#include <math.h>

namespace ledfx {
namespace {

const float TAU = 6.2831853f;

Px rgb(uint32_t c, float k = 1) { return {((c >> 16) & 0xFF) / 255.0f * k, ((c >> 8) & 0xFF) / 255.0f * k, (c & 0xFF) / 255.0f * k}; }
Px hue(float h, float k = 1) {
  h -= floorf(h);
  auto f = [](float v) { return v < 0 ? 0 : v > 1 ? 1 : v; };
  return {f(fabsf(h * 6 - 3) - 1) * k, f(2 - fabsf(h * 6 - 2)) * k, f(2 - fabsf(h * 6 - 4)) * k};
}
// Deterministic pseudo-random in [0,1) from integers — effects must be pure
// functions of time: anything stateful or dt-integrated stutters when the main
// loop's frame time jitters under LCD/WiFi load.
float hashf(uint32_t x) {
  x = x * 2654435761u;
  x ^= x >> 13;
  x = x * 2246822519u;
  x ^= x >> 16;
  return (x & 0xFFFFFF) / 16777216.0f;
}
// Light at a fractional position, split between the two nearest LEDs.
void add(Px* out, int n, float pos, Px c) {
  int i = (int)floorf(pos);
  float f = pos - i;
  if (i >= 0 && i < n) { out[i].r += c.r * (1 - f); out[i].g += c.g * (1 - f); out[i].b += c.b * (1 - f); }
  if (i + 1 >= 0 && i + 1 < n) { out[i + 1].r += c.r * f; out[i + 1].g += c.g * f; out[i + 1].b += c.b * f; }
}

// A wave of the theme colour travelling down the strip and back.
void wave(Px* out, int n, double t, uint32_t theme) {
  const double speed = 0.7 / n;  // laps per second scale
  const float lap = (float)fmod(t * speed, 1.0);  // reduce in double: float quantizes at long uptime
  for (int i = 0; i < n; i++) {
    float ph = lap * TAU - (float)i / n * TAU;
    float b = 0.5f - 0.5f * cosf(ph);          // 0..1 smooth
    b = b * b;                                  // sharpen the crest
    out[i] = rgb(theme, 0.06f + 0.94f * b);
  }
}

// Starlight: every LED breathes on its own fixed period/phase — no popping.
void starlight(Px* out, int n, double t, uint32_t theme) {
  for (int i = 0; i < n; i++) {
    const double period = 2.0 + 3.0 * hashf(i * 7 + 1);
    const float phase = hashf(i * 13 + 5);
    float x = (float)fmod(t / period, 1.0) + phase;
    x -= floorf(x);
    float b = 0.5f - 0.5f * cosf(x * TAU);
    b = b * b * b;  // long dim tails, brief bright peaks
    const bool accent = hashf(i * 29 + 3) < 0.25f;
    out[i] = accent ? hue(hashf(i * 41 + 9), b) : rgb(theme, b);
  }
}

// Comet: sweeps one direction across the strip and wraps, tail trailing behind.
// One-way motion means no reversal snap; the dark gap at wrap is invisible.
void comet(Px* out, int n, double t, uint32_t theme) {
  const double lap = 2.2;
  const float tailLen = n * 0.6f;
  const float span = n + 2.0f * tailLen + 1.0f;
  const float head = (float)fmod(t / lap, 1.0) * span - (tailLen + 0.5f);
  for (int i = 0; i < n; i++) {
    const float d = head - i;            // >0 means the head has passed (tail side)
    if (d < -0.5f || d > tailLen) { out[i] = {0, 0, 0}; continue; }
    float b = d <= 0 ? 0.5f + 0.5f * cosf(-d * 2.0f * 3.14159265f)  // smooth rise ahead of the head
                     : 0.5f + 0.5f * cosf(d / tailLen * 3.14159265f);
    out[i] = rgb(theme, b);
  }
}

// Fireworks on a deterministic schedule: launch k lifts off at a fixed time,
// so any frame's pixels are closed-form — no integrator to jitter.
void fireworks(Px* out, int n, double t, bool busy) {
  for (int i = 0; i < n; i++) out[i] = {0, 0, 0};
  const double interval = busy ? 0.7 : 2.2;
  const uint32_t kNow = (uint32_t)floor(t / interval);
  for (int64_t k = (int64_t)kNow - 3; k <= (int64_t)kNow; k++) {   // only recent launches can still shine
    if (k < 0) continue;
    const double t0 = k * interval + hashf((uint32_t)k * 3 + 1) * interval * 0.5;  // double until the difference: float rounds launch times at long uptime
    const float age = (float)(t - t0);
    if (age < 0) continue;
    const float burstAt = n * (0.45f + 0.45f * hashf((uint32_t)k * 5 + 2));
    const float riseT = 0.8f;
    if (age < riseT) {                        // rocket climbing
      const float pos = burstAt * age / riseT;
      add(out, n, pos, {0.6f, 0.45f, 0.25f});
      continue;
    }
    const float ba = age - riseT;             // time since burst
    if (ba > 1.0f) continue;
    const float fade = (1.0f - ba) * (1.0f - ba);
    const Px c = hue(hashf((uint32_t)k * 11 + 4));
    if (ba < 0.08f) add(out, n, burstAt, {1.2f * fade, 1.2f * fade, 1.2f * fade});  // flash
    for (int s = 0; s < 6; s++) {
      const float dir = (s & 1) ? 1.0f : -1.0f;
      const float v = dir * n * (0.15f + 0.35f * hashf((uint32_t)k * 17 + s * 7 + 3));
      const float pos = burstAt + v * ba;
      add(out, n, pos, {c.r * fade, c.g * fade, c.b * fade});
    }
  }
}

// Pace: a smooth metronome pulse at a runner's cadence, sweeping end to end.
void pace(Px* out, int n, double t, uint32_t theme) {
  const float x = (float)fmod(t * 3.0, 2.0);  // beats at 180 spm, reduced in double
  const float stepPos = (x < 1 ? x : x - 1) * (n - 1);
  const bool fwd = x < 1;                     // alternate direction each beat
  const float head = fwd ? stepPos : (n - 1) - stepPos;
  for (int i = 0; i < n; i++) {
    const float d = fabsf(i - head);
    float b = d > 1.5f ? 0 : 0.5f + 0.5f * cosf(d / 1.5f * 3.14159265f);
    out[i] = rgb(theme, b);
  }
}

}  // namespace

const char* name(int e) {
  static const char* const N[] = {"Gentle pulse", "Rainbow", "Starlight", "Comet", "Fireworks", "A different one every 10 minutes", "Wave", "Pace"};
  return N[e >= 0 && e < EFFECT_N ? e : 0];
}

void reset() {}  // effects are pure functions of time: nothing to forget

void step(Px* out, int n, uint32_t ms, int effect, uint32_t theme, bool busy) {
  if (n > MAX_LEDS) n = MAX_LEDS;
  // All time math stays in double precision and each effect reduces it
  // modulo its own period: float32 quantizes after weeks of uptime, but a
  // global time wrap snaps running animations — per-period reduction is
  // seamless because it is the animation's own cycle.
  const double t = (double)ms / 1000.0;
  if (effect == MIX) {  // 10 minutes each, cycling the real effects (never MIX itself)
    static const uint8_t cycle[] = {PULSE, RAINBOW, STARLIGHT, COMET, FIREWORKS, WAVE, PACE};
    effect = cycle[(ms / 600000) % (sizeof cycle)];
  }
  switch (effect) {
    case RAINBOW: {
      const float h0 = (float)fmod(t / 8.0, 1.0);
      for (int i = 0; i < n; i++) out[i] = hue(h0 + (float)i / n);
      return;
    }
    case PULSE: {
      const float x = (float)fmod(t / 2.5, 1.0);
      const Px c = rgb(theme, 0.2f + 0.8f * (0.5f - 0.5f * cosf(x * TAU)));
      for (int i = 0; i < n; i++) out[i] = c;
      return;
    }
    case WAVE: wave(out, n, t, theme); return;
    case STARLIGHT: starlight(out, n, t, theme); return;
    case COMET: comet(out, n, t, theme); return;
    case PACE: pace(out, n, t, theme); return;
    default: fireworks(out, n, t, busy); return;
  }
}

}  // namespace ledfx
