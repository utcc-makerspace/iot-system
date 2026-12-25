/*
 * PlugPilot water tube (AWD rice field): sensor decoding, reading check and pump rule.
 * No Arduino code in here, so the same file also runs in the PC test (firmware/test/).
 *
 * Level = tube height above soil - measured distance.  0 = soil surface, negative = below it.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <algorithm>

namespace tube {

// A reading is not reliable with the water closer than this to the sensor (SmartWT paper: 25-30 cm).
static const uint16_t NEAR_MM = 300;
static const uint8_t MIN_SAMPLES = 5, SAMPLES = 10;

/** A02YYUW, UART 9600 8N1: 0xFF, high, low, checksum (sum of the first three). */
class A02Parser {
 public:
  bool feed(uint8_t b, uint16_t& mm) {
    w[0] = w[1]; w[1] = w[2]; w[2] = w[3]; w[3] = b;
    if (have < 4) have++;
    if (have < 4 || w[0] != 0xFF || (uint8_t)(w[0] + w[1] + w[2]) != w[3]) return false;
    mm = (uint16_t)(w[1] << 8 | w[2]);
    have = 0;
    return true;
  }
 private:
  uint8_t w[4] = {0}, have = 0;
};

enum Err : uint8_t { OK = 0, NO_DATA = 1, UNSTABLE = 2, OUT_OF_RANGE = 3 };
static inline const char* errText(uint8_t e) {
  return e == OK ? "" : e == NO_DATA ? "no_data" : e == UNSTABLE ? "unstable" : "out_of_range";
}

struct Reading { uint8_t err = NO_DATA; bool nearWater = false; uint16_t mm = 0; };

/** Median of the samples (sorts them). maxMm: the bottom of the tube cannot be further away than this. */
static inline Reading judge(uint16_t* v, uint8_t n, uint16_t maxMm) {
  Reading r;
  if (n < MIN_SAMPLES) return r;
  std::sort(v, v + n);
  r.mm = n % 2 ? v[n / 2] : (uint16_t)((v[n / 2 - 1] + v[n / 2]) / 2);
  r.nearWater = r.mm < NEAR_MM;
  if (r.mm > maxMm) r.err = OUT_OF_RANGE;
  else if (!r.nearWater && v[n - 1 - n / 5] - v[n / 5] > 30) r.err = UNSTABLE;   // spread without the outer 20 %
  else r.err = OK;
  return r;
}

static inline int16_t levelMm(uint16_t mm, uint16_t heightMm, uint16_t factor1000) {
  return (int16_t)((int32_t)heightMm - ((int32_t)mm * factor1000 + 500) / 1000);
}

// ======================= pump rule (runs on the gateway) =======================
enum Mode : uint8_t { AWD = 0, FLOWER = 1, STOP = 2 };                 // STOP = before harvest: never starts the pump
enum Lock : uint8_t { UNLOCKED = 0, LOST_DATA = 1, MAX_RUN = 2, MANUAL_OFF = 3 };
enum Action : uint8_t { KEEP, TURN_ON, TURN_OFF };

struct PumpCfg {
  bool en = false;
  uint8_t node = 1, ch = 1, mode = AWD;
  int16_t onMm = -150, offMm = 50;
  uint16_t maxMin = 240;

  const char* check(uint8_t nodes, uint8_t channels) const {
    if (node < 1 || node > nodes) return "pump: node must be 1-8";
    if (ch < 1 || ch > channels) return "pump: ch out of range";
    if (mode > STOP) return "pump: bad mode";
    if (onMm < -250 || offMm > 100) return "pump: levels must be -25 to +10 cm";
    if (offMm - onMm < 20) return "pump: off level must be at least 2 cm above on level";
    if (maxMin < 1 || maxMin > 2880) return "pump: max_min must be 1-2880";
    return nullptr;
  }
};

/**
 * Starts the pump at the low level and stops it at the high level. While the rule is enabled it also stops
 * a pump that somebody else switched on, and it locks (no automatic start until reset) when
 *  - no good reading arrived for lossMs while the pump was running
 *  - the pump ran longer than maxMin
 *  - somebody switched off a pump that the rule had started: it must not start again under their hands
 */
class PumpRule {
 public:
  PumpCfg cfg;
  uint8_t lock = UNLOCKED;

  void begin(const PumpCfg& c, uint8_t savedLock, uint32_t now) {
    cfg = c; lock = savedLock; have = ruleOn = running = false; lastGood = now;
  }
  void reset(uint32_t now) { lock = UNLOCKED; lastGood = have ? lastGood : now; }
  bool hasData() const { return have; }

  Action onReading(bool ok, int16_t level, bool relayOn, uint32_t now) {
    if (!cfg.en || !ok) return KEEP;                     // a bad reading counts as no reading
    have = true;
    lastGood = now;
    if (level >= cfg.offMm) { ruleOn = false; return relayOn ? TURN_OFF : KEEP; }
    if (level <= cfg.onMm && !relayOn && !ruleOn && lock == UNLOCKED && cfg.mode != STOP) { ruleOn = true; return TURN_ON; }
    return KEEP;
  }

  Action loop(bool relayOn, uint32_t lossMs, uint32_t now) {
    if (!cfg.en) return KEEP;
    if (ruleOn && !relayOn) { ruleOn = false; lock = MANUAL_OFF; }
    if (relayOn && !running) runSince = now;
    running = relayOn;
    if (!relayOn) return KEEP;
    if (now - runSince >= cfg.maxMin * 60000UL) lock = MAX_RUN;
    else if (now - lastGood >= lossMs) lock = LOST_DATA;
    else return KEEP;
    ruleOn = false;
    return TURN_OFF;
  }

 private:
  bool have = false, ruleOn = false, running = false;
  uint32_t lastGood = 0, runSince = 0;
};

}  // namespace tube
