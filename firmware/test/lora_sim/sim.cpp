// PC simulation of the LoRa link: 1 gateway + nodes on a shared, lossy, half-duplex channel with real AES-CCM.
// Build and run: see firmware/test/lora_sim/README.md
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include <functional>
#include "../../src/lora_crypto.h"
#include "../../src/tube_core.h"
using namespace lora;

static std::mt19937 rng(1);
uint32_t lora::random32() { return rng(); }
static int fails = 0;
#define CHECK(c, ...) do { bool ok_ = (c); printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); puts(""); if (!ok_) fails++; } while (0)

struct Air;
struct Station : Transport {
  Air* air; std::function<void(const uint8_t*, size_t)> rx; uint32_t busyUntil = 0; bool power = true;
  bool hearsAll = false;   // the gateway hears every node; nodes hear only the gateway (worst case)
  bool ready() override; bool channelFree() override; bool send(const uint8_t* b, size_t n) override;
  uint32_t airtime(size_t n) override { return 80 + n * 4; }   // about SF9 / 125 kHz
};
struct Pkt { Station* from; std::vector<uint8_t> d; uint32_t start, end; bool hit; };
struct Air {
  uint32_t now = 0; int lossPct = 0; std::vector<Station*> st; std::vector<Pkt> fly; std::vector<std::vector<uint8_t>> log;
  std::function<bool(const std::vector<uint8_t>&)> drop;
  void step() {
    now++;
    for (size_t i = 0; i < fly.size();) {
      if (fly[i].end != now) { i++; continue; }
      Pkt p = fly[i]; fly.erase(fly.begin() + i);
      if (p.hit || (drop && drop(p.d))) continue;
      for (Station* s : st) if (s != p.from && s->power && s->busyUntil <= p.start && (int)(rng() % 100) >= lossPct) s->rx(p.d.data(), p.d.size());
    }
  }
};
bool Station::channelFree() {
  for (Pkt& p : air->fly) if (p.from != this && p.start + 15 < air->now && p.end > air->now && (hearsAll || p.from == air->st[0])) return false;
  return true;
}
bool Station::ready() { return power && busyUntil <= air->now; }
bool Station::send(const uint8_t* b, size_t n) {
  Pkt p{this, {b, b + n}, air->now, air->now + airtime(n), false};
  for (Pkt& o : air->fly) if (o.end > air->now) o.hit = p.hit = true;       // collision
  busyUntil = p.end; air->fly.push_back(p); air->log.push_back(p.d);
  return true;
}

struct Node : NodeHost {
  Station st; NodeLink link; uint8_t id, mac[3]; uint16_t mask = 0; int execs = 0; NodeInfo inf;
  void fillReport(Report& r) override { r.sensorOn = r.sensorOk = true; r.t10 = -55; r.h10 = 612; r.mask = mask; r.uptime = 7; }
  void onCommand(const Command& c) override { execs++; if (c.op == OP_SET) { if (c.val) mask |= 1 << (c.ch - 1); else mask &= ~(1 << (c.ch - 1)); } if (c.op == OP_ALL_OFF) mask = 0; }
};
struct World : GatewayHost {
  Air air; Station gs; GatewayLink gw; std::vector<Node*> nodes; uint8_t key[16];
  int up = 0, down = 0, done = 0, bad = 0, dup = 0; uint8_t gmac[3] = {9, 9, 9};
  void onNodeUp(uint8_t) override { up++; } void onNodeDown(uint8_t) override { down++; } void onReport(uint8_t) override {}
  void onCommandDone(uint8_t, const Command&, bool ok) override { ok ? done++ : bad++; } void onDuplicateId(uint8_t) override { dup++; }
  World(int n) {
    deriveKey("sim-group-code-1", 16, key);
    gs.air = &air; gs.hearsAll = true; gs.rx = [this](const uint8_t* b, size_t l) { gw.onFrame(b, l, -90, 5, air.now); };
    air.st.push_back(&gs); startGw();
    for (int i = 1; i <= n; i++) add(i, i);
  }
  void startGw() { gw.begin(key, gmac, &gs, this); }
  Node* add(uint8_t id, uint8_t m, const uint8_t* k = nullptr) {
    Node* x = new Node; x->id = id; x->mac[0] = x->mac[1] = 1; x->mac[2] = m; x->inf.relayCount = 4; x->st.air = &air;
    x->st.rx = [this, x](const uint8_t* b, size_t l) { x->link.onFrame(b, l, -91, 4, air.now); };
    x->link.begin(k ? k : key, x->mac, id, x->inf, &x->st, x, air.now);
    air.st.push_back(&x->st); nodes.push_back(x); return x;
  }
  void run(uint32_t ms) { for (uint32_t e = air.now + ms; air.now < e;) { air.step(); if (gs.power) gw.loop(air.now); for (Node* n : nodes) if (n->st.power) n->link.loop(air.now); } }
};

// ---------- water tube: battery node that boots, reports once and loses its power ----------
struct TubeNode : Node {
  int16_t level = 0;
  void fillReport(Report& r) override { r.waterOn = true; r.waterErr = tube::OK; r.levelMm = level; r.distMm = 400 - level; r.battMv = 3987; r.uptime = 6; }
};
static void tubeLink(int loss) {
  World w(0); w.air.lossPct = loss;
  TubeNode* t = new TubeNode; t->id = 3; t->mac[0] = t->mac[1] = 1; t->mac[2] = 3; t->inf.interval = 1800; t->st.air = &w.air; t->st.power = false;
  t->st.rx = [&w, t](const uint8_t* b, size_t l) { t->link.onFrame(b, l, -91, 4, w.air.now); };
  w.air.st.push_back(&t->st); w.nodes.push_back(t);
  int ok = 0, wakes = 200; uint32_t awake = 0, longest = 0;
  for (int i = 0; i < wakes; i++) {
    t->level = 50 - i; t->st.power = true;
    t->link.begin(w.key, t->mac, 3, t->inf, &t->st, t, w.air.now, true);
    uint32_t t0 = w.air.now;
    while (!t->link.delivered() && w.air.now - t0 < 20000) w.run(1);
    uint32_t d = w.air.now - t0; awake += d; if (d > longest) longest = d;
    ok += t->link.delivered() && w.gw.node(3).rep.levelMm == t->level && w.gw.node(3).rep.battMv == 3987;
    t->st.power = false; w.run(1800000 - d);
  }
  CHECK(ok >= wakes * (loss ? 98 : 100) / 100, "tube: %d of %d wake-ups delivered with %d%% loss, radio on %u ms on average, %u ms at most", ok, wakes, loss, awake / wakes, longest);
  if (!loss) CHECK(w.down == 0 && w.gw.node(3).online, "tube: stays online between wake-ups");
  w.run(1800000 * 4u);
  CHECK(!w.gw.node(3).online, "tube: reported offline after three missed wake-ups");
}

static void tubeSensor() {
  tube::A02Parser p; uint16_t mm = 0; int got = 0;
  auto frame = [](uint16_t v) { uint8_t h = v >> 8, l = v; return std::vector<uint8_t>{0xFF, h, l, (uint8_t)(0xFF + h + l)}; };
  std::vector<uint8_t> s{0x12, 0xFF, 0x01};                                // starts in the middle of a frame
  for (uint16_t v : {370, 511, 255, 0}) for (uint8_t b : frame(v)) s.push_back(b);
  auto bad = frame(400); bad[3] ^= 1; for (uint8_t b : bad) s.push_back(b);
  for (uint8_t b : frame(372)) s.push_back(b);
  std::vector<uint16_t> out; for (uint8_t b : s) if (p.feed(b, mm)) { out.push_back(mm); got++; }
  CHECK((out == std::vector<uint16_t>{370, 511, 255, 0, 372}), "sensor: frames decoded, broken one skipped (%d)", got);
  uint16_t a[10] = {370, 371, 369, 370, 900, 370, 371, 30, 370, 370};
  tube::Reading r = tube::judge(a, 10, 700);
  CHECK(r.err == tube::OK && r.mm == 370 && !r.nearWater, "sensor: median ignores two outliers");
  CHECK(tube::levelMm(r.mm, 400, 1000) == 30 && tube::levelMm(550, 400, 1000) == -150 && tube::levelMm(500, 400, 1028) == -114, "sensor: level and correction factor");
  uint16_t few[4] = {370, 370, 370, 370}; CHECK(tube::judge(few, 4, 700).err == tube::NO_DATA, "sensor: too few samples = no data");
  uint16_t un[10] = {400, 420, 440, 460, 480, 500, 520, 540, 560, 580}; CHECK(tube::judge(un, 10, 700).err == tube::UNSTABLE, "sensor: scattered readings refused");
  uint16_t far_[5] = {2000, 2000, 2000, 2000, 2000}; CHECK(tube::judge(far_, 5, 700).err == tube::OUT_OF_RANGE, "sensor: further than the tube bottom refused");
  uint16_t nr[5] = {0, 0, 250, 0, 0}; r = tube::judge(nr, 5, 700); CHECK(r.err == tube::OK && r.nearWater, "sensor: water at the sensor counts as high water");
}

// Field with one pump. min = simulated minutes; a reading every 30 min.
struct Field {
  tube::PumpRule rule; bool relay = false, data = true, leak = false; float level = 30; uint32_t now = 0; int starts = 0; float lo = 999, hi = -999;
  Field(tube::PumpCfg c = {}, uint32_t t0 = 0) { c.en = true; now = t0; rule.begin(c, 0, now); }
  void act(tube::Action a) { if (a == tube::TURN_ON) { relay = true; starts++; } if (a == tube::TURN_OFF) relay = false; }
  void run(int min) { for (int m = 0; m < min; m++) {
    now += 60000; level += relay && !leak ? 1.0f : -0.05f; if (level < -250) level = -250;
    lo = std::min(lo, level); hi = std::max(hi, level);
    if (data && (now / 60000) % 30 == 0) act(rule.onReading(true, (int16_t)level, relay, now));
    act(rule.loop(relay, 3 * 1800000u + 20000, now)); } }
};
static void pumpTests() {
  { Field f; f.run(60 * 24 * 60); CHECK(f.starts > 5 && f.lo > -156 && f.hi < 85 && !f.rule.lock, "pump: %d fills in 60 days, level %.0f to %.0f mm", f.starts, f.lo, f.hi); }
  { Field f({}, 0xFFFFFFFFu - 86400000u * 2); f.run(60 * 24 * 20); CHECK(f.starts > 1 && !f.rule.lock, "pump: works across the 49-day clock rollover"); }
  { Field f; f.level = -160; f.run(35); CHECK(f.relay, "pump: starts at the low level"); f.data = false; f.run(80); bool still = f.relay; f.run(20);
    CHECK(still && !f.relay && f.rule.lock == tube::LOST_DATA, "pump: off and locked after three missed readings");
    f.data = true; f.level = -200; f.run(120); CHECK(!f.relay, "pump: stays locked when the data comes back"); f.rule.reset(f.now); f.run(35); CHECK(f.relay, "pump: runs again after the reset"); }
  { Field f; f.level = -160; f.leak = true; f.run(35 + 241); CHECK(!f.relay && f.rule.lock == tube::MAX_RUN, "pump: off and locked after the longest run"); }
  { Field f; f.level = -160; f.run(35); f.relay = false; f.run(120); CHECK(!f.relay && f.rule.lock == tube::MANUAL_OFF && f.starts == 1, "pump: switched off by hand, does not start again"); }
  { Field f; f.level = -50; f.run(5); f.relay = true; f.run(180); CHECK(!f.relay && f.level > 40 && !f.rule.lock, "pump: started by hand, stops at the high level"); }
  { Field f; f.data = false; f.run(300); CHECK(!f.relay && !f.starts, "pump: never starts without data"); f.relay = true; f.run(1); CHECK(!f.relay, "pump: cannot be kept on without data"); }
  { tube::PumpCfg c; c.mode = tube::STOP; Field f(c); f.level = -200; f.run(3000); CHECK(!f.starts, "pump: before harvest it never starts"); }
  { Field f; CHECK(f.rule.onReading(false, -200, false, 1) == tube::KEEP && !f.rule.hasData(), "pump: a bad reading does nothing"); }
  { tube::PumpCfg c; CHECK(!c.check(8, 4), "pump: default settings valid"); c.ch = 5; CHECK(c.check(8, 4) != nullptr, "pump: missing relay refused"); c = {}; c.offMm = -140; CHECK(c.check(8, 4) != nullptr, "pump: levels too close refused"); }
}

int main() {
  tubeSensor(); pumpTests(); tubeLink(0); tubeLink(20);
  { World w(1); w.run(10000);
    CHECK(w.gw.node(1).online && w.gw.node(1).rep.t10 == -55 && w.gw.node(1).rep.h10 == 612, "node joins, negative temperature and humidity arrive");
    CHECK(w.gw.node(1).info.relayCount == 4, "node info arrives");
    uint32_t t0 = w.air.now; w.gw.command(1, {OP_SET, 2, 1}, t0); while (!w.done && w.air.now - t0 < 9000) w.run(1);
    CHECK(w.nodes[0]->mask == 2 && w.gw.node(1).rep.mask == 2, "relay command executed and confirmed after %u ms", w.air.now - t0);
    w.gs.power = false; w.run(200000);
    CHECK(w.nodes[0]->link.sinceHeard(w.air.now) > 180000, "node notices a dead gateway (fail-safe condition)");
    w.gs.power = true; w.startGw(); w.run(120000);
    CHECK(w.gw.node(1).online, "node comes back after a gateway restart");
    w.nodes[0]->st.power = false; w.run(130000);
    CHECK(!w.gw.node(1).online && w.down == 1, "gateway marks a silent node offline");
    CHECK(!w.gw.command(1, {OP_SET, 1, 1}, w.air.now), "command to an offline node is refused"); }

  for (int seed = 1; seed <= 5; seed++) for (int loss : {10, 20}) { rng.seed(seed); World w(8); w.air.lossPct = loss; w.run(300000);
    auto online = [&] { int on = 0; for (int i = 1; i <= 8; i++) on += w.gw.node(i).online; return on; };
    int first = online(), extra = 0;                      // with heavy loss a node may drop out for a moment: it must come back by itself
    while (online() < 8 && extra < 180) { w.run(1000); extra++; }
    CHECK(online() == 8, "8 nodes online with %d%% packet loss (%d after 5 min, all after %d s more)", loss, first, extra);
    int sent = 0; w.done = w.bad = 0;                    // far more commands than in real use: one every 4 s
    for (int k = 0; k < 400; k++) { int i = 1 + k % 8; Command c{OP_SET, (uint8_t)(1 + k % 4), (uint8_t)(rng() & 1)}; if (w.gw.command(i, c, w.air.now)) sent++; w.run(4000); }
    w.run(60000);
    int over = w.gw.replaced(), real = sent - over;      // overtaken in the queue by a newer command for the same relay: only the newer one counts
    CHECK(w.done >= real * (loss == 10 ? 98 : 95) / 100, "%d of %d commands confirmed with %d%% loss (%d more overtaken)", w.done, real, loss, over);
    CHECK(w.done + w.bad == real, "every other command is reported as failed (%d)", w.bad);
    bool same = true; for (int i = 1; i <= 8; i++) if (w.gw.node(i).online) same &= w.gw.node(i).rep.mask == w.nodes[i - 1]->mask;
    CHECK(same, "gateway and node relay states agree"); }

  { World w(1); w.run(10000); int seen = 0;
    w.air.drop = [&](const std::vector<uint8_t>& d) { return d[1] == REPORT && seen++ < 2; };
    w.gw.command(1, {OP_SET, 1, 1}, w.air.now); w.run(12000);
    CHECK(w.nodes[0]->execs == 1 && w.done == 1, "lost confirmations: command repeated on air but executed once"); }

  { World w(1); w.run(10000); w.gw.command(1, {OP_SET, 1, 1}, w.air.now); w.run(8000); w.gw.command(1, {OP_SET, 1, 0}, w.air.now); w.run(8000);
    auto rec = w.air.log; int ex = w.nodes[0]->execs; uint32_t c0 = w.gw.node(1).ctr;
    for (auto& d : rec) { w.nodes[0]->link.onFrame(d.data(), d.size(), -50, 9, w.air.now); w.gw.onFrame(d.data(), d.size(), -50, 9, w.air.now); w.run(300); }
    CHECK(w.nodes[0]->execs == ex && w.nodes[0]->mask == 0, "replayed recordings do not switch a relay");
    w.run(70000); CHECK(w.gw.node(1).online && w.gw.node(1).ctr > c0 && w.up == 1, "link survives the replay");
    // node restarts: recordings of its earlier session must not be accepted either
    w.nodes[0]->link.begin(w.key, w.nodes[0]->mac, 1, w.nodes[0]->inf, &w.nodes[0]->st, w.nodes[0], w.air.now); w.run(20000);
    ex = w.nodes[0]->execs; c0 = w.gw.node(1).ctr;
    for (auto& d : rec) { w.nodes[0]->link.onFrame(d.data(), d.size(), -50, 9, w.air.now); w.gw.onFrame(d.data(), d.size(), -50, 9, w.air.now); }
    CHECK(w.nodes[0]->execs == ex && w.gw.node(1).ctr == c0, "recordings from before a restart are refused");
    std::vector<uint8_t> f = rec.back(); int okc = 0; Endpoint e; e.init(w.key, w.gmac); Frame fr;
    for (size_t i = 0; i < f.size(); i++) { auto g = f; g[i] ^= 1; okc += e.open(g.data(), g.size(), fr); }
    CHECK(e.open(f.data(), f.size(), fr) && !okc, "any changed byte is detected"); }

  { World w(1); uint8_t k2[16]; deriveKey("another-group-code", 18, k2); w.add(2, 2, k2); w.add(1, 3); w.run(90000);
    CHECK(!w.gw.node(2).used, "node with another group code cannot join");
    CHECK(w.dup > 0 && w.gw.node(1).online, "second board with the same node number is reported");
    }

  { World w(3); w.run(3600000); size_t bytes = 0; uint32_t air = 0; for (auto& d : w.air.log) { bytes += d.size(); air += 80 + d.size() * 4; }
    CHECK(w.down == 0, "3 nodes stable for one hour, channel in use %.1f%%", air / 36000.0); }
  printf("%d failed\n", fails); return fails;
}
