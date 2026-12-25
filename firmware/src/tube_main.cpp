/*
 * PlugPilot water tube node: measures the water level in a perforated tube (AWD rice field) and sends it
 * to a PlugPilot LoRa gateway. No relays: the pump is switched by the gateway, which always has power.
 *
 *  wake -> median of 10 readings -> send, wait for the confirmation -> DONE to the TPL5110, which cuts the power.
 *  Without a TPL5110 the board goes to deep sleep for the same interval instead (uses far more battery).
 *
 *  - USB setup: same newline-delimited JSON as the other firmwares. A command keeps the board awake for 10 minutes.
 *  - Hold BOOT (GPIO0) for 5 s => factory reset
 */
#include <Arduino.h>
#include <esp_task_wdt.h>
#include "lora_radio.h"
#include "tube_core.h"

#ifndef FW_VERSION
#define FW_VERSION "1.0.0-local"
#endif

// Wiring (fixed): also in web/awd-tube.html
static const uint8_t PIN_SENSOR_RX = 34;    // <- A02YYUW TX (its RX stays open: filtered readings)
static const uint8_t PIN_BATT = 35;         // battery / 2 (100k + 100k), tapped behind the TPL5110 so it is off too
static const uint8_t PIN_DONE = 33;         // -> TPL5110 DONE, 10k to GND
static const uint8_t BOOT_BTN_PIN = 0;
static const uint32_t MEASURE_MS = 5000, LINK_MS = 20000, SERVICE_MS = 600000, WDT_S = 15;

struct TubeSettings {
  uint16_t intervalS = 1800;   // must match the timer set on the TPL5110
  uint16_t heightMm = 400;     // sensor above the soil
  uint16_t depthMm = 250;      // tube below the soil
  uint16_t factor = 1000;      // correction x1000, from a comparison with a ruler

  void load() {
    Preferences p;
    p.begin("tube", true);
    if (p.isKey("int")) intervalS = p.getUShort("int", intervalS);
    if (p.isKey("height")) heightMm = p.getUShort("height", heightMm);
    if (p.isKey("depth")) depthMm = p.getUShort("depth", depthMm);
    if (p.isKey("factor")) factor = p.getUShort("factor", factor);
    p.end();
  }
  void save() const {
    Preferences p;
    p.begin("tube", false);
    p.putUShort("int", intervalS);
    p.putUShort("height", heightMm);
    p.putUShort("depth", depthMm);
    p.putUShort("factor", factor);
    p.end();
  }
  const char* merge(JsonObjectConst o) {
    long i = o["interval_s"] | (long)intervalS, h = o["height_mm"] | (long)heightMm, d = o["depth_mm"] | (long)depthMm, f = o["factor"] | (long)factor;
    if (i < 60 || i > 7200) return "tube: interval_s must be 60-7200";
    if (h < 300 || h > 1500) return "tube: height_mm must be 300-1500";
    if (d < 100 || d > 1000) return "tube: depth_mm must be 100-1000";
    if (f < 900 || f > 1100) return "tube: factor must be 900-1100";
    intervalS = i; heightMm = h; depthMm = d; factor = f;
    return nullptr;
  }
};

lora::Settings cfg;
TubeSettings tcfg;
lora::Sx1276 radio;
lora::NodeLink linkUp;
uint8_t mac[6], key[16];
bool linkOn = false;

tube::A02Parser parser;
uint16_t samples[tube::SAMPLES];
uint8_t sampleN = 0;
uint32_t measureAt = 0;
tube::Reading reading;
bool measured = false;
uint16_t battMv = 0;

enum class Phase { Measure, Link } phase = Phase::Measure;
uint32_t linkAt = 0;
bool service = false;                 // somebody works on the board over USB
uint32_t serviceAt = 0;

// ---------- measuring ----------
static void startMeasure() {
  while (Serial1.available()) Serial1.read();
  parser = tube::A02Parser();
  sampleN = 0;
  measureAt = millis();
}

/** true when a new reading is ready */
static bool measureTask() {
  while (Serial1.available() && sampleN < tube::SAMPLES) {
    uint16_t mm;
    if (parser.feed(Serial1.read(), mm)) samples[sampleN++] = mm;
  }
  if (sampleN < tube::SAMPLES && millis() - measureAt < MEASURE_MS) return false;
  uint8_t n = sampleN;
  reading = tube::judge(samples, n, tcfg.heightMm + tcfg.depthMm + 50);
  uint32_t mv = 0;
  for (int i = 0; i < 8; i++) mv += analogReadMilliVolts(PIN_BATT);
  mv = mv / 8 * 2;
  battMv = mv < 2000 ? 0 : mv;        // no divider connected
  measured = true;
  Serial.printf("# tube: %u samples, %u mm, level %d mm%s, battery %u mV %s\n", n, reading.mm,
                tube::levelMm(reading.mm, tcfg.heightMm, tcfg.factor), reading.nearWater ? " (too close to the sensor)" : "",
                battMv, tube::errText(reading.err));
  return true;
}

// ---------- LoRa ----------
struct Host : lora::NodeHost {
  void fillReport(lora::Report& r) override {
    r.uptime = millis() / 1000;
    r.waterOn = true;
    r.waterErr = reading.err;
    r.waterNear = reading.nearWater;
    r.distMm = reading.mm;
    r.levelMm = tube::levelMm(reading.mm, tcfg.heightMm, tcfg.factor);
    r.battMv = battMv;
  }
  void onCommand(const lora::Command&) override {}     // nothing to switch here
} host;

static void loraTask() {
  if (!linkOn) return;
  uint8_t buf[lora::MAX_FRAME];
  int rssi = 0, snr = 0;
  size_t n = radio.poll(buf, sizeof(buf), rssi, snr);
  if (n) linkUp.onFrame(buf, n, rssi, snr, millis());
  linkUp.loop(millis());
}

[[noreturn]] static void powerDown() {
  Serial.printf("# tube: %s after %lu ms, next in %u s\n", !linkOn ? "no group code" : linkUp.delivered() ? "delivered" : "NOT delivered",
                (unsigned long)millis(), tcfg.intervalS);
  Serial.flush();
  radio.sleep();
  for (int i = 0; i < 3; i++) {       // the TPL5110 reacts to a rising edge
    digitalWrite(PIN_DONE, HIGH);
    delay(50);
    digitalWrite(PIN_DONE, LOW);
    delay(50);
  }
  // Still running: no TPL5110, or powered from USB.
  uint64_t us = tcfg.intervalS * 1000000ULL;
  esp_sleep_enable_timer_wakeup(us - us / 50 + esp_random() % (uint32_t)(us / 25));   // +-2 %: nodes drift apart
  esp_deep_sleep_start();
  for (;;) {}
}

// ---------- USB ----------
static void reply(JsonDocument& d) { serializeJson(d, Serial); Serial.println(); }
static void replyError(const char* type, const char* msg) {
  JsonDocument d;
  d["ok"] = false; d["type"] = type; d["error"] = msg;
  reply(d);
}

static void factoryReset() {
  Serial.println("# factory reset: clearing NVS");
  Preferences p;
  for (const char* ns : {"cfg", "relay", "sched", "wifi", "lora", "tube", "pump"}) { p.begin(ns, false); p.clear(); p.end(); }
  delay(200);
  ESP.restart();
}

static void sendInfo() {
  JsonDocument d;
  d["ok"] = true;
  d["type"] = "info";
  JsonObject i = d["info"].to<JsonObject>();
  i["fw"] = FW_VERSION;
  i["role"] = "lora_tube";
  i["chip"] = ESP.getChipModel();
  i["rev"] = ESP.getChipRevision();
  i["flash_mb"] = ESP.getFlashChipSize() / (1024 * 1024);
  char m[18];
  snprintf(m, sizeof(m), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  i["mac"] = m;
  i["device_id"] = "tube-" + String(cfg.nodeId);
  i["relay_pins"].to<JsonArray>();
  JsonObject t = i["tube"].to<JsonObject>();
  t["interval_s"] = tcfg.intervalS;
  t["height_mm"] = tcfg.heightMm;
  t["depth_mm"] = tcfg.depthMm;
  t["factor"] = tcfg.factor;
  t["batt_mv"] = battMv;
  if (measured) {
    t["ok"] = reading.err == tube::OK;
    t["error"] = tube::errText(reading.err);
    t["near"] = reading.nearWater;
    t["dist_mm"] = reading.mm;
    t["level_mm"] = tube::levelMm(reading.mm, tcfg.heightMm, tcfg.factor);
  }
  JsonObject l = i["lora"].to<JsonObject>();
  cfg.toJson(l);
  l["node"] = cfg.nodeId;
  l["radio"] = radio.ok();
  l["error"] = radio.error();
  l["joined"] = linkUp.joined();
  if (linkUp.heard()) { l["rssi"] = linkUp.rssi(); l["snr"] = linkUp.snr(); }
  reply(d);
}

static void handleCommand(const char* line) {
  JsonDocument req, d;
  service = true;
  serviceAt = millis();
  if (deserializeJson(req, line)) { replyError("parse", "invalid json"); return; }
  String cmd = req["cmd"] | "";
  if (cmd == "info") { sendInfo(); return; }
  d["ok"] = true;
  d["type"] = cmd;
  if (cmd == "set_config") {
    lora::Settings next = cfg;
    TubeSettings tnext = tcfg;
    const char* e = next.merge(req["lora"].as<JsonObjectConst>());
    if (!e) e = tnext.merge(req["tube"].as<JsonObjectConst>());
    if (e) { replyError("set_config", e); return; }
    next.save();
    tnext.save();
    d["rebooting"] = true;
    reply(d); Serial.flush(); delay(300); ESP.restart();
  } else if (cmd == "reboot") {
    reply(d); Serial.flush(); delay(200); ESP.restart();
  } else if (cmd == "factory_reset") {
    reply(d); Serial.flush(); factoryReset();
  } else if (cmd == "sleep") {
    reply(d); powerDown();
  } else {
    replyError("unknown", "unknown cmd");
    return;
  }
}

static void serialTask() {
  static char buf[1024];
  static size_t len = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      buf[len] = 0;
      if (buf[0] == '{') handleCommand(buf);
      len = 0;
    } else if (len < sizeof(buf) - 1) buf[len++] = c;
    else { len = 0; replyError("parse", "line too long"); }
  }
}

/** true while BOOT is held */
static bool buttonTask() {
  static uint32_t pressedAt = 0;
  if (digitalRead(BOOT_BTN_PIN) == HIGH) { pressedAt = 0; return false; }
  if (!pressedAt) pressedAt = millis();
  else if (millis() - pressedAt > 5000) factoryReset();
  return true;
}

void setup() {
  digitalWrite(PIN_DONE, LOW);        // first of all: do not switch ourselves off
  pinMode(PIN_DONE, OUTPUT);
  Serial.begin(115200);
  cfg.load();
  tcfg.load();
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  pinMode(BOOT_BTN_PIN, INPUT_PULLUP);
  Serial.printf("\n# PlugPilot water tube fw=%s node=%u every %u s\n", FW_VERSION, cfg.nodeId, tcfg.intervalS);

  if (cfg.code.isEmpty()) {
    Serial.println("# lora: no group code yet, set it in the web app over USB (radio stays silent)");
    service = true;                   // new board: wait for its setup, but not forever on a battery
    serviceAt = millis();
  } else {
    linkOn = lora::deriveKey(cfg.code.c_str(), cfg.code.length(), key);
    lora::NodeInfo inf;
    inf.interval = tcfg.intervalS;
    strlcpy(inf.fw, FW_VERSION, sizeof(inf.fw));
    radio.use(cfg);
    // before the first analogRead(); the link starts sending after the first measurement
    lora::withEntropy([&] { linkUp.begin(key, mac + 3, cfg.nodeId, inf, &radio, &host, millis(), true); });
  }

  analogSetPinAttenuation(PIN_BATT, ADC_11db);
  Serial1.begin(9600, SERIAL_8N1, PIN_SENSOR_RX, -1);
  startMeasure();
  esp_task_wdt_init(WDT_S, true);
  esp_task_wdt_add(NULL);
}

static void startLink() {
  phase = Phase::Link;
  linkAt = millis();
  if (linkOn) radio.begin(cfg);
}

void loop() {
  static bool waitNext = false;
  static uint32_t nextMeasure = 0;
  serialTask();
  bool held = buttonTask();

  if (phase == Phase::Measure) {
    if (measureTask()) startLink();
  } else {
    loraTask();
    if (service) {                    // live readings for setup and calibration
      if (millis() - serviceAt > SERVICE_MS) powerDown();
      if (waitNext && (int32_t)(millis() - nextMeasure) >= 0) { waitNext = false; startMeasure(); }
      if (!waitNext && measureTask()) { waitNext = true; nextMeasure = millis() + 1000; }
    } else if (!held && (!linkOn || linkUp.delivered() || millis() - linkAt > LINK_MS)) powerDown();
  }
  esp_task_wdt_reset();
  delay(2);
}
