// LoRa gateway part of the Wi-Fi firmware (build flag LORA_GATEWAY). Included by main.cpp.
// Every node appears on MQTT as its own board "<gateway id>-n<node>" with the usual topics, plus
// "via" in its info so the dashboard knows it depends on this gateway.
#pragma once
#include "lora_radio.h"
#include "pump_gateway.h"

lora::Settings loraCfg;
lora::Sx1276 loraRadio;
lora::GatewayLink loraLink;
bool loraOn = false;
uint16_t loraKnown = 0;            // bit n = node n+1 has joined before (NVS), so it can be shown as offline after a reboot
time_t waterTs[lora::MAX_NODES] = {0};   // when the last water level arrived (0 = clock not set)
uint16_t loraDup = 0;              // node numbers used by two boards

static String nodeName(uint8_t id) { return cfg.deviceId + "-n" + String(id); }
static String nodePrefix(uint8_t id) { return cfg.base + "/" + nodeName(id) + "/"; }

static void nodeStatus(uint8_t id) {
  if (mqtt.connected()) mqtt.publish((nodePrefix(id) + "status").c_str(), loraLink.node(id).online ? "online" : "offline", true);
}

static void nodeRelay(uint8_t id, uint8_t i) {
  if (!mqtt.connected()) return;
  mqtt.publish((nodePrefix(id) + "relay/" + String(i + 1) + "/state").c_str(), (loraLink.node(id).rep.mask >> i) & 1 ? "ON" : "OFF", true);
}

static void nodeInfoOut(uint8_t id) {
  if (!mqtt.connected()) return;
  const lora::NodeState& n = loraLink.node(id);
  JsonDocument d;
  d["id"] = nodeName(id);
  d["fw"] = n.info.fw;
  d["chip"] = "ESP32";
  d["via"] = cfg.deviceId;
  d["link"] = "lora";
  d["node"] = id;
  d["interval"] = n.info.interval;
  if (n.rep.waterOn) d["kind"] = "tube";
  JsonArray a = d["relays"].to<JsonArray>();
  for (uint8_t i = 0; i < n.info.relayCount; i++) { JsonObject r = a.add<JsonObject>(); r["ch"] = i + 1; r["gpio"] = n.info.pins[i]; }
  String out;
  serializeJson(d, out);
  mqtt.publish((nodePrefix(id) + "info").c_str(), out.c_str(), true);
}

static void nodeData(uint8_t id) {
  if (!mqtt.connected()) return;
  const lora::NodeState& n = loraLink.node(id);
  String p = nodePrefix(id), out;
  JsonDocument d;
  d["link"] = "lora";
  d["rssi"] = n.rssi;             // gateway hears the node
  d["snr"] = n.snr;
  d["rssi_node"] = n.rep.rssi;    // node hears the gateway
  d["uptime"] = n.rep.uptime;
  d["trip"] = n.rep.trip == lora::TRIP_LINK ? "link_lost" : n.rep.trip == lora::TRIP_MAX_ON ? "max_on" : "";
  serializeJson(d, out);
  mqtt.publish((p + "telemetry").c_str(), out.c_str(), false);
  if (n.rep.waterOn) {
    const lora::Report& r = n.rep;
    bool ok = r.waterErr == tube::OK;
    String lv = ok ? String(r.levelMm / 10.0f, 1) : String();
    JsonDocument w;
    w["ok"] = ok;
    if (ok) { w["level"] = serialized(lv); w["dist"] = serialized(String(r.distMm / 10.0f, 1)); }   // cm
    else w["error"] = tube::errText(r.waterErr);
    if (r.waterNear) w["near"] = true;
    if (r.battMv) w["batt"] = serialized(String(r.battMv / 1000.0f, 2));
    if (waterTs[id - 1]) w["ts"] = (uint32_t)waterTs[id - 1];
    out = "";
    serializeJson(w, out);
    mqtt.publish((p + "water").c_str(), out.c_str(), true);
    mqtt.publish((p + "water/level").c_str(), lv.c_str(), true);   // plain number for other apps, "" on a fault
  }
  if (!n.rep.sensorOn) return;
  String t = n.rep.sensorOk ? String(n.rep.t10 / 10.0f, 1) : String(), h = n.rep.sensorOk ? String(n.rep.h10 / 10.0f, 1) : String();
  JsonDocument s;
  s["type"] = "SHT3x";
  s["ok"] = n.rep.sensorOk;
  if (n.rep.sensorOk) { s["t"] = serialized(t); s["h"] = serialized(h); } else s["error"] = "read_failed";
  out = "";
  serializeJson(s, out);
  mqtt.publish((p + "sensor").c_str(), out.c_str(), true);
  mqtt.publish((p + "sensor/temperature").c_str(), t.c_str(), true);
  mqtt.publish((p + "sensor/humidity").c_str(), h.c_str(), true);
}

static void nodeSubscribe(uint8_t id) {
  if (!mqtt.connected()) return;
  for (const char* t : {"relay/+/set", "cmd"}) mqtt.subscribe((nodePrefix(id) + t).c_str(), 1);
}

static void nodeAll(uint8_t id) {
  nodeInfoOut(id);
  nodeStatus(id);
  for (uint8_t i = 0; i < loraLink.node(id).info.relayCount; i++) nodeRelay(id, i);
  nodeData(id);
}

static void saveKnown() { prefs.begin("lora", false); prefs.putUShort("known", loraKnown); prefs.end(); }

struct LoraHost : lora::GatewayHost {
  uint16_t shown[lora::MAX_NODES] = {0};
  void onNodeUp(uint8_t id) override {
    stamp(id);
    const lora::NodeState& n = loraLink.node(id);
    Serial.printf("# lora: node %u online (%d dBm, SNR %d, %u relays)\n", id, n.rssi, n.snr, n.info.relayCount);
    loraDup &= ~(1u << (id - 1));
    if (!(loraKnown & (1u << (id - 1)))) { loraKnown |= 1u << (id - 1); saveKnown(); }
    nodeSubscribe(id);
    shown[id - 1] = n.rep.mask;
    nodeAll(id);
  }
  void onNodeDown(uint8_t id) override { Serial.printf("# lora: node %u offline\n", id); nodeStatus(id); }
  void stamp(uint8_t id) {
    time_t t = time(nullptr);
    waterTs[id - 1] = t > 1600000000 ? t : 0;
  }
  void onReport(uint8_t id) override {
    stamp(id);
    pumpOnReport(id, loraLink.node(id).rep);
    uint16_t m = loraLink.node(id).rep.mask, diff = m ^ shown[id - 1];
    for (uint8_t i = 0; i < loraLink.node(id).info.relayCount; i++) if ((diff >> i) & 1) nodeRelay(id, i);
    shown[id - 1] = m;
    nodeData(id);
  }
  void onCommandDone(uint8_t id, const lora::Command& c, bool ok) override {
    Serial.printf("# lora: node %u command %u CH%u %s\n", id, c.op, c.ch, ok ? "done" : "NOT confirmed");
    // echo the real state either way (confirms the command, or shows that nothing changed)
    if (c.op == lora::OP_SET) nodeRelay(id, c.ch - 1);
    else for (uint8_t i = 0; i < loraLink.node(id).info.relayCount; i++) nodeRelay(id, i);
  }
  void onDuplicateId(uint8_t id) override {
    if (!(loraDup & (1u << (id - 1)))) Serial.printf("# lora: TWO boards use node number %u, change one of them\n", id);
    loraDup |= 1u << (id - 1);
  }
} loraHost;

// Called at the very start of setup(), before Wi-Fi.
static void loraSetupEarly() {
  pumpSetupEarly();
  loraCfg.load();
  prefs.begin("lora", true);
  loraKnown = prefs.isKey("known") ? prefs.getUShort("known", 0) : 0;
  prefs.end();
  if (loraCfg.code.isEmpty()) return;
  uint8_t mac[6], key[16];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  if (!lora::deriveKey(loraCfg.code.c_str(), loraCfg.code.length(), key)) return;
  lora::withEntropy([&] { loraLink.begin(key, mac + 3, &loraRadio, &loraHost); });
  loraOn = true;
}

static void loraSetup() {
  if (loraOn) loraRadio.begin(loraCfg);
  else Serial.println("# lora: no group code yet, set it in the web app over USB (radio stays silent)");
}

// Three missed reports in a row = no data. Unknown node (gateway just started): the longest interval.
static uint32_t pumpLossMs() {
  const lora::NodeState& n = loraLink.node(pump.cfg.node);
  return (n.used ? n.info.interval : 7200) * 3000UL + 20000;
}

static void loraTask() {
  pumpTask(pumpLossMs());
  if (!loraOn) return;
  uint8_t buf[lora::MAX_FRAME];
  int rssi = 0, snr = 0;
  size_t n = loraRadio.poll(buf, sizeof(buf), rssi, snr);
  if (n) loraLink.onFrame(buf, n, rssi, snr, millis());
  loraLink.loop(millis());
}

static void loraOnMqttConnected() {
  mqtt.subscribe((topicPrefix + "pump/set").c_str(), 1);
  publishPump();
  for (uint8_t id = 1; id <= lora::MAX_NODES; id++) {
    if (!(loraKnown & (1u << (id - 1)))) continue;
    nodeSubscribe(id);
    if (loraLink.node(id).online) nodeAll(id); else nodeStatus(id);
  }
}

// Returns true when the topic belongs to a node or to the pump rule.
static bool loraOnMqtt(const String& topic, String p) {
  if (topic == topicPrefix + "pump/set") {
    JsonDocument d;
    const char* e = deserializeJson(d, p) ? "pump: invalid JSON" : pumpApply(d.as<JsonObjectConst>());
    if (e) { Serial.printf("# %s\n", e); publishPump(e); }
    return true;
  }
  String head = cfg.base + "/" + cfg.deviceId + "-n";
  if (!topic.startsWith(head)) return false;
  int slash = topic.indexOf('/', head.length());
  int id = topic.substring(head.length(), slash).toInt();
  if (slash < 0 || !lora::GatewayLink::validId(id)) return true;
  String sub = topic.substring(slash + 1);
  const lora::NodeState& n = loraLink.node(id);
  p.toUpperCase();
  lora::Command c = {0, 0, 0};
  if (sub.startsWith("relay/") && sub.endsWith("/set")) {
    int ch = sub.substring(6, sub.length() - 4).toInt();
    if (ch < 1 || ch > n.info.relayCount) return true;
    c = {lora::OP_SET, (uint8_t)ch, 0};
    if (p == "ON" || p == "1" || p == "TRUE") c.val = 1;
    else if (p == "OFF" || p == "0" || p == "FALSE") c.val = 0;
    else if (p == "TOGGLE") c.val = !((n.rep.mask >> (ch - 1)) & 1);
    else return true;
  } else if (sub == "cmd") {
    if (p == "ALL_OFF") c.op = lora::OP_ALL_OFF;
    else if (p == "REBOOT") c.op = lora::OP_REBOOT;
    else if (p == "PING") { if (n.online) nodeAll(id); else nodeStatus(id); return true; }   // answered from the last report: saves airtime
    else if (p == "FORGET") {
      loraLink.forget(id);
      loraKnown &= ~(1u << (id - 1));
      saveKnown();
      return true;
    } else return true;
    if (n.rep.waterOn) return true;       // a tube sleeps and has nothing to switch
  } else return true;
  if (!loraLink.command(id, c, millis())) {
    Serial.printf("# lora: node %d offline or queue full, command dropped\n", id);
    nodeStatus(id);
  }
  return true;
}

static void loraInfo(JsonObject l) {
  loraCfg.toJson(l);
  l["radio"] = loraRadio.ok();
  l["error"] = loraRadio.error();
  JsonArray a = l["nodes"].to<JsonArray>();
  for (uint8_t id = 1; id <= lora::MAX_NODES; id++) {
    if (!(loraKnown & (1u << (id - 1)))) continue;
    const lora::NodeState& n = loraLink.node(id);
    JsonObject o = a.add<JsonObject>();
    o["node"] = id;
    o["online"] = n.online;
    if (n.used) { o["rssi"] = n.rssi; o["snr"] = n.snr; o["seen_s"] = (millis() - n.lastSeen) / 1000; }
    if ((loraDup >> (id - 1)) & 1) o["duplicate"] = true;
  }
}
