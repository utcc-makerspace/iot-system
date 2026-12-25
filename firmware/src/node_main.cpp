/*
 * PlugPilot LoRa node: relays + SHT3x sensor in the field, no Wi-Fi.
 * Talks to a PlugPilot LoRa gateway (lora_proto.h), which shows it as a normal board on MQTT.
 *
 *  - Relays always start OFF, and go OFF by themselves when the gateway has not been heard for
 *    lost_off_s, or when one relay has been ON for max_on_s
 *  - USB provisioning: the same newline-delimited JSON as the Wi-Fi firmware (docs/DESIGN.md)
 *  - Hold BOOT (GPIO0) for 5 s => factory reset
 */
#include <Arduino.h>
#include <Wire.h>
#include <esp_task_wdt.h>
#include "lora_radio.h"

#ifndef FW_VERSION
#define FW_VERSION "1.0.0-local"
#endif

static const uint8_t SAFE_PINS[] = {4, 13, 16, 17, 21, 22, 25, 27, 32, 33};   // Wi-Fi firmware list minus the radio pins
static const uint8_t DEFAULT_PINS[] = {16, 17, 25, 27};
static const uint8_t SDA_PIN = 21, SCL_PIN = 22, BOOT_BTN_PIN = 0;
static const uint32_t SENSOR_MS = 10000, WDT_S = 15;
static_assert(sizeof(SAFE_PINS) <= lora::MAX_CH, "report has room for MAX_CH relays");

Preferences prefs;
lora::Settings cfg;
lora::Sx1276 radio;
lora::NodeLink linkUp;
uint8_t mac[6], key[16];
bool linkOn = false;                 // group code set and key ready

uint8_t relayPins[lora::MAX_CH], relayCount = 0;
uint16_t relayMask = 0, lowMask = 0xFFFF;
uint32_t onSince[lora::MAX_CH];
uint8_t trip = lora::TRIP_NONE;
uint32_t rebootAt = 0;

struct { bool enabled = false, ok = false; uint8_t addr = 0; float t = 0, h = 0; const char* err = "not_found"; uint32_t at = 0; bool tried = false; } sht;

// ---------- relays ----------
static bool isSafePin(int p) { for (uint8_t s : SAFE_PINS) if (s == p) return true; return false; }
static uint16_t chBits() { return (1u << relayCount) - 1; }

static void setRelay(uint8_t i, bool on, const char* source) {
  if (i >= relayCount) return;
  bool was = relayMask & (1u << i);
  if (on && !was) onSince[i] = millis();
  if (on) relayMask |= 1u << i; else relayMask &= ~(1u << i);
  bool low = lowMask & (1u << i);
  digitalWrite(relayPins[i], on != low ? HIGH : LOW);
  Serial.printf("# relay CH%u GPIO%u -> %s (active-%s) [%s]\n", i + 1, relayPins[i], on ? "ON" : "OFF", low ? "low" : "high", source);
}

static void loadRelays() {
  prefs.begin("cfg", true);
  lowMask = prefs.isKey("low_mask") ? prefs.getUShort("low_mask", 0xFFFF) : 0xFFFF;
  size_t n = prefs.isKey("pins") ? prefs.getBytesLength("pins") : 0;
  bool have = n >= 1 && n <= sizeof(relayPins) && prefs.getBytes("pins", relayPins, n) == n;
  prefs.end();
  for (size_t k = 0; have && k < n; k++) if (!isSafePin(relayPins[k])) have = false;
  if (!have) { n = sizeof(DEFAULT_PINS); memcpy(relayPins, DEFAULT_PINS, n); }
  relayCount = n;
  for (uint8_t i = 0; i < relayCount; i++) {
    digitalWrite(relayPins[i], (lowMask & (1u << i)) ? HIGH : LOW);   // OFF level first, then output: no click at boot
    pinMode(relayPins[i], OUTPUT);
  }
}

// The two rules that keep a pump from running with nobody in control.
static void safetyTask() {
  if (!relayMask) return;
  uint32_t now = millis();
  if (linkOn && linkUp.heard() && linkUp.sinceHeard(now) > cfg.lostOffS * 1000UL) {
    Serial.printf("# safety: no gateway for %u s, all relays OFF\n", cfg.lostOffS);
    for (uint8_t i = 0; i < relayCount; i++) if (relayMask & (1u << i)) setRelay(i, false, "safety");
    trip = lora::TRIP_LINK;
    return;
  }
  if (!cfg.maxOnS) return;
  for (uint8_t i = 0; i < relayCount; i++)
    if ((relayMask & (1u << i)) && now - onSince[i] > cfg.maxOnS * 1000UL) {
      Serial.printf("# safety: CH%u was ON for %u s\n", i + 1, cfg.maxOnS);
      setRelay(i, false, "safety");
      trip = lora::TRIP_MAX_ON;
      linkUp.reportSoon(now);
    }
}

// ---------- SHT3x (same protocol as the Wi-Fi firmware) ----------
static uint8_t shtCrc(const uint8_t* d) {
  uint8_t c = 0xFF;
  for (int i = 0; i < 2; i++) {
    c ^= d[i];
    for (int b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x31) : (uint8_t)(c << 1);
  }
  return c;
}

static const char* shtRead() {
  if (!sht.addr) {
    for (uint8_t a : {0x44, 0x45}) { Wire.beginTransmission(a); if (Wire.endTransmission() == 0) { sht.addr = a; break; } }
    if (!sht.addr) return "not_found";
  }
  Wire.beginTransmission(sht.addr);
  Wire.write(0x24);
  Wire.write(0x00);
  if (Wire.endTransmission() != 0) { sht.addr = 0; return "no_ack"; }
  delay(16);
  uint8_t b[6];
  if (Wire.requestFrom((int)sht.addr, 6) != 6) return "short_read";
  for (uint8_t& x : b) x = Wire.read();
  if (shtCrc(b) != b[2] || shtCrc(b + 3) != b[5]) return "crc";
  sht.t = -45.0f + 175.0f * (float)((b[0] << 8) | b[1]) / 65535.0f;
  sht.h = 100.0f * (float)((b[3] << 8) | b[4]) / 65535.0f;
  return "";
}

static void sensorTask() {
  if (!sht.enabled || (sht.tried && millis() - sht.at < SENSOR_MS)) return;
  sht.at = millis();
  sht.tried = true;
  sht.err = shtRead();
  sht.ok = !*sht.err;
}

// ---------- LoRa ----------
struct Host : lora::NodeHost {
  void fillReport(lora::Report& r) override {
    r.uptime = millis() / 1000;
    r.sensorOn = sht.enabled && (sht.addr || sht.ok);
    r.sensorOk = sht.ok;
    r.t10 = lroundf(sht.t * 10);
    r.h10 = lroundf(sht.h * 10);
    r.mask = relayMask;
    r.trip = trip;
  }
  void onCommand(const lora::Command& c) override {
    if (c.op == lora::OP_SET) {
      if (c.val) trip = lora::TRIP_NONE;
      setRelay(c.ch - 1, c.val, "lora");
    } else if (c.op == lora::OP_ALL_OFF) {
      for (uint8_t i = 0; i < relayCount; i++) setRelay(i, false, "lora");
    } else if (c.op == lora::OP_REBOOT) {
      Serial.println("# reboot requested over LoRa");
      rebootAt = millis() + 3000;      // confirm to the gateway first
    }
  }
} host;

static void loraTask() {
  if (!linkOn) return;
  uint8_t buf[lora::MAX_FRAME];
  int rssi = 0, snr = 0;
  bool was = linkUp.joined();
  size_t n = radio.poll(buf, sizeof(buf), rssi, snr);
  if (n) linkUp.onFrame(buf, n, rssi, snr, millis());
  linkUp.loop(millis());
  if (linkUp.joined() != was)
    Serial.printf(was ? "# lora: gateway lost, searching ...\n" : "# lora: joined gateway as node %u (%d dBm, SNR %d)\n", cfg.nodeId, rssi, snr);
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
  for (const char* ns : {"cfg", "relay", "sched", "wifi", "lora"}) { prefs.begin(ns, false); prefs.clear(); prefs.end(); }
  delay(200);
  ESP.restart();
}

static String deviceName() {
  char b[24];
  snprintf(b, sizeof(b), "node-%u", cfg.nodeId);
  return b;
}

static void sendInfo() {
  JsonDocument d;
  d["ok"] = true;
  d["type"] = "info";
  JsonObject i = d["info"].to<JsonObject>();
  i["fw"] = FW_VERSION;
  i["role"] = "lora_node";
  i["chip"] = ESP.getChipModel();
  i["rev"] = ESP.getChipRevision();
  i["flash_mb"] = ESP.getFlashChipSize() / (1024 * 1024);
  char m[18];
  snprintf(m, sizeof(m), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  i["mac"] = m;
  i["device_id"] = deviceName();
  i["relay_count"] = relayCount;
  i["low_mask"] = lowMask & chBits();
  i["active_low"] = (lowMask & chBits()) == chBits();
  i["relay_mask"] = relayMask;
  JsonArray pins = i["relay_pins"].to<JsonArray>();
  for (uint8_t k = 0; k < relayCount; k++) pins.add(relayPins[k]);
  JsonArray safe = i["safe_pins"].to<JsonArray>();
  for (uint8_t s : SAFE_PINS) safe.add(s);
  JsonObject sn = i["sensor"].to<JsonObject>();
  sn["type"] = "SHT3x";
  sn["enabled"] = sht.enabled;
  sn["present"] = sht.addr != 0;
  sn["ok"] = sht.ok;
  if (sht.addr) sn["addr"] = sht.addr;
  if (sht.ok) { sn["t"] = serialized(String(sht.t, 1)); sn["h"] = serialized(String(sht.h, 1)); }
  else if (sht.enabled) sn["error"] = sht.err;
  JsonObject l = i["lora"].to<JsonObject>();
  cfg.toJson(l);
  l["node"] = cfg.nodeId;
  l["report_s"] = cfg.reportS;
  l["lost_off_s"] = cfg.lostOffS;
  l["max_on_s"] = cfg.maxOnS;
  l["radio"] = radio.ok();
  l["error"] = radio.error();
  l["joined"] = linkUp.joined();
  if (linkUp.heard()) {
    l["rssi"] = linkUp.rssi();
    l["snr"] = linkUp.snr();
    l["heard_s"] = linkUp.sinceHeard(millis()) / 1000;
  }
  l["trip"] = trip;
  reply(d);
}

static void handleCommand(const char* line) {
  JsonDocument req, d;
  if (deserializeJson(req, line)) { replyError("parse", "invalid json"); return; }
  String cmd = req["cmd"] | "";
  if (cmd == "info") { sendInfo(); return; }
  d["ok"] = true;
  d["type"] = cmd;

  if (cmd == "set_config") {
    uint8_t np[lora::MAX_CH];
    size_t n = 0;
    if (!req["relay_pins"].isNull()) {
      JsonArrayConst a = req["relay_pins"].as<JsonArrayConst>();
      if (a.size() < 1 || a.size() > sizeof(SAFE_PINS)) { replyError("set_config", "relay_pins: choose 1-10 pins"); return; }
      for (JsonVariantConst v : a) {
        int p = v | -1;
        bool dup = false;
        for (size_t k = 0; k < n; k++) dup |= np[k] == p;
        if (!isSafePin(p) || dup) { replyError("set_config", "relay_pins: GPIO not allowed (used by the LoRa radio, boot or flash)"); return; }
        np[n++] = p;
      }
    }
    lora::Settings next = cfg;
    const char* e = next.merge(req["lora"].as<JsonObjectConst>());
    if (e) { replyError("set_config", e); return; }
    next.save();
    if (n) { prefs.begin("cfg", false); prefs.putBytes("pins", np, n); prefs.end(); }
    d["rebooting"] = true;
    reply(d);
    Serial.flush();
    delay(300);
    ESP.restart();
  } else if (cmd == "relay") {
    int ch = req["ch"] | 0;
    String st = req["state"] | "TOGGLE";
    st.toUpperCase();
    if (ch < 1 || ch > relayCount || (st != "ON" && st != "OFF" && st != "TOGGLE")) { replyError("relay", "bad ch/state"); return; }
    trip = lora::TRIP_NONE;
    setRelay(ch - 1, st == "TOGGLE" ? !(relayMask & (1u << (ch - 1))) : st == "ON", "usb");
    linkUp.reportSoon(millis());
    d["ch"] = ch;
    d["state"] = (relayMask & (1u << (ch - 1))) ? "ON" : "OFF";
  } else if (cmd == "polarity") {
    int ch = req["ch"] | 0;
    if (ch < 1 || ch > relayCount || !req["active_low"].is<bool>()) { replyError("polarity", "bad ch/active_low"); return; }
    if (req["active_low"].as<bool>()) lowMask |= 1u << (ch - 1); else lowMask &= ~(1u << (ch - 1));
    prefs.begin("cfg", false); prefs.putUShort("low_mask", lowMask); prefs.end();
    setRelay(ch - 1, relayMask & (1u << (ch - 1)), "polarity");
    d["ch"] = ch;
    d["active_low"] = req["active_low"].as<bool>();
    d["low_mask"] = lowMask & chBits();
  } else if (cmd == "reboot") {
    reply(d); Serial.flush(); delay(200); ESP.restart();
  } else if (cmd == "factory_reset") {
    reply(d); Serial.flush(); factoryReset();
  } else {
    replyError("unknown", "unknown cmd");
    return;
  }
  reply(d);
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

static void buttonTask() {
  static uint32_t pressedAt = 0;
  if (digitalRead(BOOT_BTN_PIN) == HIGH) pressedAt = 0;
  else if (!pressedAt) pressedAt = millis();
  else if (millis() - pressedAt > 5000) factoryReset();
}

void setup() {
  loadRelays();                       // first of all: every relay to OFF
  Serial.begin(115200);
  cfg.load();
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  pinMode(BOOT_BTN_PIN, INPUT_PULLUP);

  sht.enabled = true;
  for (uint8_t i = 0; i < relayCount; i++) if (relayPins[i] == SDA_PIN || relayPins[i] == SCL_PIN) sht.enabled = false;
  if (sht.enabled) { Wire.begin(SDA_PIN, SCL_PIN, 100000); Wire.setTimeOut(50); }

  Serial.printf("\n# PlugPilot LoRa node fw=%s node=%u relays=%u\n", FW_VERSION, cfg.nodeId, relayCount);
  if (cfg.code.isEmpty()) {
    Serial.println("# lora: no group code yet, set it in the web app over USB (radio stays silent)");
  } else {
    lora::NodeInfo inf;
    inf.relayCount = relayCount;
    memcpy(inf.pins, relayPins, relayCount);
    inf.interval = cfg.reportS;
    strlcpy(inf.fw, FW_VERSION, sizeof(inf.fw));
    linkOn = lora::deriveKey(cfg.code.c_str(), cfg.code.length(), key);
    radio.use(cfg);
    lora::withEntropy([&] { linkUp.begin(key, mac + 3, cfg.nodeId, inf, &radio, &host, millis()); });
    radio.begin(cfg);
  }
  esp_task_wdt_init(WDT_S, true);
  esp_task_wdt_add(NULL);
}

void loop() {
  serialTask();
  loraTask();
  sensorTask();
  safetyTask();
  buttonTask();
  if (rebootAt && (int32_t)(millis() - rebootAt) >= 0) ESP.restart();
  esp_task_wdt_reset();
  delay(2);
}
