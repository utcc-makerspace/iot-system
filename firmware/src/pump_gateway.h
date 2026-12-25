// Pump rule on the LoRa gateway: a water tube node decides when one of the gateway's own relays runs.
// Included by lora_gateway.h. The rule itself is in tube_core.h (tested on the PC).
//   <prefix>pump       retained: settings + state
//   <prefix>pump/set   {"en":true,"node":1,"ch":1,"mode":"awd","on":-15,"off":5,"max_min":240}  or  {"reset":true}
#pragma once
#include "tube_core.h"

tube::PumpRule pump;
static const char* const PUMP_MODE[] = {"awd", "flower", "stop"};
static const char* const PUMP_LOCK[] = {"", "lost_data", "max_run", "manual_off"};

static bool pumpOn() { return pump.cfg.en && relayOn(pump.cfg.ch - 1); }

static void publishPump(const char* error = nullptr) {
  if (!mqtt.connected()) return;
  const tube::PumpCfg& c = pump.cfg;
  JsonDocument d;
  d["en"] = c.en;
  d["node"] = c.node;
  d["ch"] = c.ch;
  d["mode"] = PUMP_MODE[c.mode];
  d["on"] = serialized(String(c.onMm / 10.0f, 1));
  d["off"] = serialized(String(c.offMm / 10.0f, 1));
  d["max_min"] = c.maxMin;
  d["lock"] = PUMP_LOCK[pump.lock];
  d["has_data"] = pump.hasData();
  if (error) d["error"] = error;
  String out;
  serializeJson(d, out);
  mqtt.publish((topicPrefix + "pump").c_str(), out.c_str(), error == nullptr);
}

static void savePumpLock() {
  prefs.begin("pump", false);
  if (prefs.getUChar("lock", 0) != pump.lock) prefs.putUChar("lock", pump.lock);
  prefs.end();
}

// Before initRelays(): after a power cut the pump waits for a fresh reading, whatever it did before.
static void pumpSetupEarly() {
  tube::PumpCfg c;
  uint8_t lock = 0;
  prefs.begin("pump", true);
  if (prefs.isKey("en")) {
    c.en = prefs.getBool("en", false);
    c.node = prefs.getUChar("node", c.node);
    c.ch = prefs.getUChar("ch", c.ch);
    c.mode = prefs.getUChar("mode", c.mode);
    c.onMm = prefs.getShort("on", c.onMm);
    c.offMm = prefs.getShort("off", c.offMm);
    c.maxMin = prefs.getUShort("max", c.maxMin);
  }
  if (prefs.isKey("lock")) lock = prefs.getUChar("lock", 0);
  prefs.end();
  if (c.check(lora::MAX_NODES, cfg.relayCount)) c = tube::PumpCfg();   // e.g. fewer relays than before
  if (lock > tube::MANUAL_OFF) lock = 0;
  pump.begin(c, lock, millis());
  if (c.en) bootOffMask = 1u << (c.ch - 1);
}

static void pumpAct(tube::Action a) {
  if (a == tube::KEEP) return;
  setRelay(pump.cfg.ch - 1, a == tube::TURN_ON ? "ON" : "OFF", "tube");
}

static void pumpOnReport(uint8_t id, const lora::Report& r) {
  if (!pump.cfg.en || id != pump.cfg.node || !r.waterOn) return;
  bool first = !pump.hasData();
  pumpAct(pump.onReading(r.waterErr == tube::OK, r.levelMm, pumpOn(), millis()));
  if (first && pump.hasData()) publishPump();
}

static void pumpTask(uint32_t lossMs) {
  uint8_t was = pump.lock;
  tube::Action a = pump.loop(pumpOn(), lossMs, millis());
  pumpAct(a);
  if (pump.lock != was || a != tube::KEEP) {
    Serial.printf("# pump: locked (%s)\n", PUMP_LOCK[pump.lock]);
    savePumpLock();
    publishPump();
  }
}

static const char* pumpApply(JsonObjectConst o) {
  if (o.isNull()) return "pump: expected a JSON object";
  if (o["reset"] | false) {
    pump.reset(millis());
    savePumpLock();
    publishPump();
    return nullptr;
  }
  tube::PumpCfg c = pump.cfg;
  c.en = o["en"] | c.en;
  long node = o["node"] | (long)c.node, ch = o["ch"] | (long)c.ch, mx = o["max_min"] | (long)c.maxMin;
  float on = o["on"] | c.onMm / 10.0f, off = o["off"] | c.offMm / 10.0f;
  if (node < 1 || node > 255 || ch < 1 || ch > 255 || mx < 1 || mx > 65535 || !(fabsf(on) < 1000) || !(fabsf(off) < 1000)) return "pump: value out of range";
  c.node = node; c.ch = ch; c.maxMin = mx;
  c.onMm = lroundf(on * 10); c.offMm = lroundf(off * 10);
  if (!o["mode"].isNull()) {
    String m = o["mode"] | "";
    int k = -1;
    for (int i = 0; i < 3; i++) if (m == PUMP_MODE[i]) k = i;
    if (k < 0) return "pump: bad mode";
    c.mode = k;
  }
  const char* e = c.check(lora::MAX_NODES, cfg.relayCount);
  if (e) return e;
  if (pumpOn() && (!c.en || c.ch != pump.cfg.ch)) setRelay(pump.cfg.ch - 1, "OFF", "tube");   // never leave a pump behind without its rule
  prefs.begin("pump", false);
  prefs.putBool("en", c.en);
  prefs.putUChar("node", c.node);
  prefs.putUChar("ch", c.ch);
  prefs.putUChar("mode", c.mode);
  prefs.putShort("on", c.onMm);
  prefs.putShort("off", c.offMm);
  prefs.putUShort("max", c.maxMin);
  prefs.end();
  if (pumpOn()) setRelay(c.ch - 1, "OFF", "tube");    // new settings start from a known state
  pump.begin(c, tube::UNLOCKED, millis());
  savePumpLock();
  Serial.printf("# pump rule %s: node %u -> CH%u, on %d mm, off %d mm, max %u min\n", c.en ? "on" : "off", c.node, c.ch, c.onMm, c.offMm, c.maxMin);
  publishPump();
  return nullptr;
}
