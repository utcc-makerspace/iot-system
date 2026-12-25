// SX1276 / RFM95 radio (RadioLib) + LoRa settings, shared by the gateway and the node firmware.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <SPI.h>
#include <RadioLib.h>
#include <bootloader_random.h>
#include <esp_system.h>
#include "lora_crypto.h"

namespace lora {

uint32_t random32() { return esp_random(); }

// Wiring (fixed): also in web/js/lora.js. GPIO5 is a strapping pin, fine here: NSS idles HIGH.
static const uint8_t PIN_SCK = 18, PIN_MISO = 19, PIN_MOSI = 23, PIN_NSS = 5, PIN_RST = 14, PIN_DIO0 = 26;

// ---------- settings (NVS namespace "lora") ----------
struct Settings {
  uint32_t khz = 923200;    // Thailand: 920-925 MHz
  uint8_t sf = 9;           // 7 = short range/fast ... 11 = long range/slow
  int8_t dbm = 14;
  String code;              // group code; written over USB only and never sent back
  // node only
  uint8_t nodeId = 1;
  uint16_t reportS = 30;
  uint16_t lostOffS = 180;  // no contact with the gateway for this long: relays OFF
  uint16_t maxOnS = 1800;   // one relay ON longer than this: OFF. 0 = no limit

  void load() {
    Preferences p;
    p.begin("lora", true);
    if (p.isKey("khz")) khz = p.getUInt("khz", khz);
    if (p.isKey("sf")) sf = p.getUChar("sf", sf);
    if (p.isKey("dbm")) dbm = p.getChar("dbm", dbm);
    if (p.isKey("code")) code = p.getString("code", "");
    if (p.isKey("node")) nodeId = p.getUChar("node", nodeId);
    if (p.isKey("report")) reportS = p.getUShort("report", reportS);
    if (p.isKey("lost")) lostOffS = p.getUShort("lost", lostOffS);
    if (p.isKey("maxon")) maxOnS = p.getUShort("maxon", maxOnS);
    p.end();
  }
  void save() const {
    Preferences p;
    p.begin("lora", false);
    p.putUInt("khz", khz);
    p.putUChar("sf", sf);
    p.putChar("dbm", dbm);
    p.putString("code", code);
    p.putUChar("node", nodeId);
    p.putUShort("report", reportS);
    p.putUShort("lost", lostOffS);
    p.putUShort("maxon", maxOnS);
    p.end();
  }

  // Takes the "lora" object of set_config. Returns an error text, or nullptr when everything is valid.
  const char* merge(JsonObjectConst o) {
    long k = o["khz"] | (long)khz, s = o["sf"] | (long)sf, d = o["dbm"] | (long)dbm, id = o["node"] | (long)nodeId;
    long rep = o["report_s"] | (long)reportS, lost = o["lost_off_s"] | (long)lostOffS, mx = o["max_on_s"] | (long)maxOnS;
    if (k < 920200 || k > 924800) return "lora: frequency must be 920.2-924.8 MHz";
    if (s < 7 || s > 11) return "lora: sf must be 7-11";
    if (d < 2 || d > 17) return "lora: power must be 2-17 dBm";
    if (id < 1 || id > MAX_NODES) return "lora: node must be 1-8";
    if (rep < 10 || rep > 3600) return "lora: report_s must be 10-3600";
    if (lost < rep * 3 || lost > 14400) return "lora: lost_off_s must be at least 3x report_s (max 14400)";
    if (mx < 0 || mx > 43200) return "lora: max_on_s must be 0-43200";
    if (o["code"].is<const char*>()) {
      String c = o["code"].as<const char*>();
      c.trim();
      if (c.length() < 12 || c.length() > 63) return "lora: group code must be 12-63 characters";
      code = c;
    }
    khz = k; sf = s; dbm = d; nodeId = id; reportS = rep; lostOffS = lost; maxOnS = mx;
    return nullptr;
  }

  void toJson(JsonObject o) const {
    o["khz"] = khz;
    o["sf"] = sf;
    o["dbm"] = dbm;
    o["has_code"] = !code.isEmpty();
  }
};

static inline bool isRadioPin(int p) {
  return p == PIN_SCK || p == PIN_MISO || p == PIN_MOSI || p == PIN_NSS || p == PIN_RST || p == PIN_DIO0;
}

// esp_random() is only truly random with an RF or ADC entropy source running. Call this at the very start
// of setup(), before Wi-Fi or any analogRead(), with the function that draws the random numbers.
template <typename F> static void withEntropy(F f) {
  bootloader_random_enable();
  delay(2);
  f();
  bootloader_random_disable();
}

// ---------- radio ----------
static volatile bool dio0Fired = false;
static void IRAM_ATTR onDio0() { dio0Fired = true; }

class Sx1276 : public Transport {
 public:
  const char* error() const { return err; }        // "" = working
  bool ok() const { return up; }

  /** Needed before the link is started: it asks for airtimes. */
  void use(const Settings& s) { set = &s; }

  void begin(const Settings& s) {
    use(s);
    SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_NSS);
    start();
  }

  bool ready() override { return up && !sending; }

  // Modem status: bit 0 signal detected, bit 1 synchronized, bit 3 valid header
  bool channelFree() override {
    if (!dio0Fired && !(radio.getModemStatus() & 0x0B)) { busySince = 0; return true; }
    if (!busySince) busySince = millis() | 1;
    return millis() - busySince > airtime(MAX_FRAME) + 1000;   // longer than any frame of ours: noise, don't stay silent forever
  }

  uint32_t airtime(size_t len) override {
    // Semtech AN1200.13; 125 kHz, CR 4/5, 8-symbol preamble, explicit header, CRC on
    float ts = (float)(1UL << set->sf) / 125.0f;
    int de = set->sf >= 11 ? 1 : 0;
    float x = ceilf((8.0f * len - 4.0f * set->sf + 28 + 16) / (4.0f * (set->sf - 2 * de)));
    return (uint32_t)((12.25f + 8 + (x > 0 ? x * 5 : 0)) * ts) + 1;
  }

  bool send(const uint8_t* buf, size_t len) override {
    if (!ready()) return false;
    dio0Fired = false;
    if (radio.startTransmit(const_cast<uint8_t*>(buf), len) != RADIOLIB_ERR_NONE) { fail("tx_failed"); return false; }
    sending = true;
    sentAt = millis();
    sendMs = airtime(len);
    return true;
  }

  void sleep() { if (up) radio.sleep(); up = false; triedAt = millis(); }

  /** Returns the length of a received frame, 0 if there is none. Call often. */
  size_t poll(uint8_t* buf, size_t max, int& rssi, int& snr) {
    if (!up) {
      if (millis() - triedAt > 10000) start();
      return 0;
    }
    if (sending) {
      if (dio0Fired) { sending = false; radio.finishTransmit(); listen(); }
      else if (millis() - sentAt > sendMs + 1000) { sending = false; fail("no_dio0"); }   // DIO0 wire missing
      return 0;
    }
    if (!dio0Fired) return 0;
    dio0Fired = false;
    size_t n = radio.getPacketLength();
    bool good = false;
    if (n > 0 && n <= max) {
      good = radio.readData(buf, n) == RADIOLIB_ERR_NONE;
      rssi = lroundf(radio.getRSSI());
      snr = lroundf(radio.getSNR());
    }
    listen();
    return good ? n : 0;
  }

 private:
  void start() {
    triedAt = millis();
    sending = false;
    int16_t st = radio.begin(set->khz / 1000.0f, 125.0f, set->sf, 5, RADIOLIB_SX127X_SYNC_WORD, set->dbm, 8, 0);
    if (st == RADIOLIB_ERR_NONE) st = radio.setCRC(true);
    if (st != RADIOLIB_ERR_NONE) {
      fail(st == RADIOLIB_ERR_CHIP_NOT_FOUND ? "not_found" : "config_failed");
      return;
    }
    radio.setPacketReceivedAction(onDio0);
    up = true;
    if (listen()) {
      err = "";
      Serial.printf("# lora: SX1276 ready, %.3f MHz SF%u %d dBm\n", set->khz / 1000.0f, set->sf, set->dbm);
    }
  }
  bool listen() {
    dio0Fired = false;
    if (radio.startReceive() == RADIOLIB_ERR_NONE) return true;
    fail("rx_failed");
    return false;
  }
  void fail(const char* e) {
    if (strcmp(err, e)) Serial.printf("# lora: radio problem (%s), check wiring; retry every 10 s\n", e);
    err = e;
    up = false;
    triedAt = millis();
  }

  Module mod{PIN_NSS, PIN_DIO0, PIN_RST, RADIOLIB_NC};
  SX1276 radio{&mod};
  const Settings* set = nullptr;
  const char* err = "off";
  bool up = false, sending = false;
  uint32_t triedAt = 0, sentAt = 0, sendMs = 0, busySince = 0;
};

}  // namespace lora
