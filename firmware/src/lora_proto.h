/*
 * PlugPilot LoRa link: point-to-point protocol between one gateway and up to 8 nodes.
 * No Arduino / radio code in here, so the same file also runs in the PC simulation (firmware/test/).
 *
 * Frame:  [0] 'P'  [1] type  [2] node id  [3..5] sender MAC  [6..11] sender session  [12..15] counter
 *         [16..]  AES-128-CCM ciphertext, 8-byte tag.  Bytes 0-15 are authenticated.
 * Nonce = bytes 3..15: a session is 48 random bits drawn at every boot and the counter only goes up,
 * so a nonce is not reused even after the flash was erased.
 *
 * Replay protection: the gateway answers JOIN with a random challenge. Every later frame in both
 * directions carries that challenge and must have a higher counter than the last one accepted.
 *
 *   node  JOIN     -> gateway          who I am, relay pins, report interval
 *   node <- WELCOME   gateway          challenge
 *   node  REPORT   -> gateway          sensor, relay states, last command done
 *   node <- ACK       gateway
 *   node <- CMD       gateway          repeated until a REPORT confirms it
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace lora {

static const uint8_t MAGIC = 'P';
static const uint8_t MAX_NODES = 8;        // node ids 1..8; the simulation shows 16 nodes would jam the channel
static const uint8_t MAX_CH = 10;          // relay channels on a node
static const size_t HDR = 16, TAG = 8, MAX_PT = 40, MAX_FRAME = HDR + MAX_PT + TAG;

enum Type : uint8_t { JOIN = 1, WELCOME = 2, REPORT = 3, ACK = 4, CMD = 5 };
enum Op : uint8_t { OP_SET = 1, OP_ALL_OFF = 2, OP_REBOOT = 3, OP_PING = 4 };
enum Trip : uint8_t { TRIP_NONE = 0, TRIP_LINK = 1, TRIP_MAX_ON = 2 };   // why the node switched relays off by itself

// ---- supplied by the platform (lora_crypto.h) ----
bool ccmSeal(const uint8_t key[16], const uint8_t nonce[13], const uint8_t* aad, size_t aadLen,
             const uint8_t* pt, size_t n, uint8_t* ct, uint8_t* tag);
bool ccmOpen(const uint8_t key[16], const uint8_t nonce[13], const uint8_t* aad, size_t aadLen,
             const uint8_t* ct, size_t n, const uint8_t* tag, uint8_t* pt);
uint32_t random32();

struct NodeInfo {
  uint8_t relayCount = 0;
  uint8_t pins[MAX_CH] = {0};
  uint16_t interval = 30;       // seconds between reports
  char fw[12] = {0};
};

struct Report {
  uint32_t uptime = 0;
  bool sensorOn = false, sensorOk = false;
  int16_t t10 = 0;              // 0.1 C
  uint16_t h10 = 0;             // 0.1 %RH
  uint16_t mask = 0;            // relay states
  int8_t rssi = 0, snr = 0;     // how well the node hears the gateway
  uint8_t trip = TRIP_NONE;
  // water tube only (appended to the frame; other boards ignore it)
  bool waterOn = false, waterNear = false;
  uint8_t waterErr = 0;         // tube::Err
  uint16_t distMm = 0, battMv = 0;   // battMv 0 = not measured
  int16_t levelMm = 0;
};

struct Command { uint8_t op, ch, val; };

class Transport {
 public:
  virtual bool ready() = 0;                                   // radio present and not transmitting
  virtual bool channelFree() = 0;                             // false while somebody else is heard transmitting
  virtual bool send(const uint8_t* buf, size_t len) = 0;      // starts a transmission
  virtual uint32_t airtime(size_t len) = 0;                   // ms
};

// ---- byte helpers (little endian) ----
struct Writer {
  uint8_t b[MAX_PT]; size_t n = 0;
  void u8(uint8_t v) { if (n < MAX_PT) b[n++] = v; }
  void u16(uint16_t v) { u8(v); u8(v >> 8); }
  void u32(uint32_t v) { u16(v); u16(v >> 16); }
  void raw(const void* p, size_t k) { for (size_t i = 0; i < k; i++) u8(((const uint8_t*)p)[i]); }
};
struct Reader {
  const uint8_t* b; size_t len, n = 0; bool ok = true;
  Reader(const uint8_t* p, size_t l) : b(p), len(l) {}
  uint8_t u8() { if (n >= len) { ok = false; return 0; } return b[n++]; }
  uint16_t u16() { uint16_t a = u8(); return a | (uint16_t)(u8() << 8); }
  uint32_t u32() { uint32_t a = u16(); return a | ((uint32_t)u16() << 16); }
};

struct Frame {
  uint8_t type = 0, id = 0, mac[3] = {0}, sess[6] = {0};
  uint32_t ctr = 0;
  uint8_t pt[MAX_PT]; size_t n = 0;
};

// Identity + counter of this board; builds and opens frames.
class Endpoint {
 public:
  void init(const uint8_t k[16], const uint8_t m[3]) {
    memcpy(key, k, 16);
    memcpy(mac, m, 3);
    uint32_t a = random32(), b = random32();
    memcpy(sess, &a, 4);
    memcpy(sess + 4, &b, 2);
    ctr = 0;
  }
  size_t seal(uint8_t type, uint8_t id, const Writer& w, uint8_t* out) {
    ctr++;
    out[0] = MAGIC; out[1] = type; out[2] = id;
    memcpy(out + 3, mac, 3);
    memcpy(out + 6, sess, 6);
    for (int i = 0; i < 4; i++) out[12 + i] = (uint8_t)(ctr >> (8 * i));
    if (!ccmSeal(key, out + 3, out, HDR, w.b, w.n, out + HDR, out + HDR + w.n)) return 0;
    return HDR + w.n + TAG;
  }
  bool open(const uint8_t* in, size_t len, Frame& f) const {
    if (len < HDR + TAG || len > MAX_FRAME || in[0] != MAGIC) return false;
    f.type = in[1]; f.id = in[2];
    memcpy(f.mac, in + 3, 3);
    memcpy(f.sess, in + 6, 6);
    f.ctr = (uint32_t)in[12] | (uint32_t)in[13] << 8 | (uint32_t)in[14] << 16 | (uint32_t)in[15] << 24;
    f.n = len - HDR - TAG;
    return ccmOpen(key, in + 3, in, HDR, in + HDR, f.n, in + len - TAG, f.pt);
  }
  uint32_t counter() const { return ctr; }
 private:
  uint8_t key[16], mac[3], sess[6];
  uint32_t ctr = 0;
};

static inline uint32_t jitter(uint32_t max) { return max ? random32() % max : 0; }
static inline bool due(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

// ======================= node side =======================
class NodeHost {
 public:
  virtual void fillReport(Report& r) = 0;
  virtual void onCommand(const Command& c) = 0;   // must only change outputs; never called twice for one command
};

class NodeLink {
 public:
  static const uint8_t TRIES = 6;

  void begin(const uint8_t key[16], const uint8_t mac[3], uint8_t nodeId, const NodeInfo& inf, Transport* t, NodeHost* h, uint32_t now, bool quick = false) {
    ep.init(key, mac);
    acked = false;
    fast = quick;
    id = nodeId; info = inf; tx = t; host = h;
    joinedFlag = false;
    everHeard = false;
    lastHeard = now;
    joinWait = fast ? 500 : 3000;
    nextAt = quick ? now + jitter(t->airtime(MAX_FRAME))       // battery node: woken by its own timer, every second counts
                   : now + 500 + jitter(t->airtime(MAX_FRAME) * 12);   // after a power cut all nodes start together
  }

  bool joined() const { return joinedFlag; }
  bool heard() const { return everHeard; }
  bool delivered() const { return acked; }       // the gateway confirmed a report since begin()
  uint32_t sinceHeard(uint32_t now) const { return now - lastHeard; }
  int8_t rssi() const { return lastRssi; }
  int8_t snr() const { return lastSnr; }
  void reportSoon(uint32_t now) { if (joinedFlag) { waiting = false; tries = 0; nextAt = now + 60 + jitter(120); } }

  void loop(uint32_t now) {
    if (!due(now, nextAt) || !tx->ready()) return;
    if (!tx->channelFree()) { nextAt = now + 20 + jitter(tx->airtime(MAX_FRAME)); return; }
    if (!joinedFlag) { sendJoin(now); return; }
    if (waiting && tries >= TRIES) {          // gateway restarted or out of range: start over
      joinedFlag = waiting = false;
      joinWait = fast ? 500 : 3000;
      nextAt = now + jitter(1000);
      return;
    }
    sendReport(now);
  }

  void onFrame(const uint8_t* buf, size_t len, int rssiDbm, int snrDb, uint32_t now) {
    Frame f;
    if (len > 2 && (buf[2] != id || (buf[1] != WELCOME && buf[1] != ACK && buf[1] != CMD))) return;
    if (!ep.open(buf, len, f)) return;
    Reader r(f.pt, f.n);
    if (f.type == WELCOME) {
      uint32_t forCtr = r.u32(), c = r.u32();
      uint8_t s[6];
      for (uint8_t& x : s) x = r.u8();
      if (!r.ok || joinedFlag || !joinCtr || forCtr != joinCtr || !ep.isMe(s)) return;   // answers exactly my last JOIN
      chal = c;
      memcpy(gwSess, f.sess, 6);
      memcpy(gwMac, f.mac, 3);
      gwCtr = f.ctr;
      cmdSeq = 0;
      joinCtr = 0;
      joinedFlag = true;
      waiting = false;
      tries = 0;
      nextAt = now + 60 + jitter(200);
      mark(rssiDbm, snrDb, now);
      return;
    }
    if (!joinedFlag || r.u32() != chal || memcmp(f.sess, gwSess, 6) || memcmp(f.mac, gwMac, 3) || f.ctr <= gwCtr) return;
    if (f.type == ACK) {
      uint32_t c = r.u32();
      if (!r.ok) return;
      gwCtr = f.ctr;
      mark(rssiDbm, snrDb, now);
      if (waiting && c >= firstCtr) {
        waiting = false;
        acked = true;
        tries = 0;
        uint32_t ms = info.interval * 1000UL;
        nextAt = now + ms * 3 / 4 + jitter(ms / 4);      // wide spread: nodes that collided once drift apart
      }
    } else if (f.type == CMD) {
      uint32_t seq = r.u32();
      Command c;
      c.op = r.u8(); c.ch = r.u8(); c.val = r.u8();
      if (!r.ok) return;
      gwCtr = f.ctr;
      mark(rssiDbm, snrDb, now);
      if (seq > cmdSeq) { cmdSeq = seq; host->onCommand(c); }
      reportSoon(now);       // also for a repeated command: its confirmation was lost
    }
  }

 private:
  struct Ep : Endpoint {
    uint8_t mySess[6];
    void init(const uint8_t k[16], const uint8_t m[3]) {
      Endpoint::init(k, m);
      uint8_t tmp[MAX_FRAME];
      Writer w;
      seal(0, 0, w, tmp);          // read the session back from a header; never transmitted
      memcpy(mySess, tmp + 6, 6);
    }
    bool isMe(const uint8_t s[6]) const { return !memcmp(s, mySess, 6); }
  };

  void mark(int r, int s, uint32_t now) {
    everHeard = true;
    lastHeard = now;
    lastRssi = r < -128 ? -128 : r > 0 ? 0 : r;
    lastSnr = s;
  }
  void sendJoin(uint32_t now) {
    Writer w;
    w.u8(info.relayCount);
    w.raw(info.pins, MAX_CH);
    w.u16(info.interval);
    w.raw(info.fw, sizeof(info.fw));
    uint8_t out[MAX_FRAME];
    size_t n = ep.seal(JOIN, id, w, out);
    if (n && tx->send(out, n)) joinCtr = ep.counter();
    nextAt = now + tx->airtime(MAX_FRAME) * 2 + joinWait + jitter(joinWait);
    if (!fast) joinWait = joinWait * 2 > 30000 ? 30000 : joinWait * 2;   // a battery node gives up soon anyway
  }
  void sendReport(uint32_t now) {
    Report rp;
    host->fillReport(rp);
    Writer w;
    w.u32(chal);
    w.u32(rp.uptime);
    w.u8((rp.sensorOn ? 1 : 0) | (rp.sensorOk ? 2 : 0) | (rp.waterOn ? 4 : 0) | (rp.waterNear ? 8 : 0));
    w.u16((uint16_t)rp.t10);
    w.u16(rp.h10);
    w.u16(rp.mask);
    w.u32(cmdSeq);
    w.u8((uint8_t)lastRssi);
    w.u8((uint8_t)lastSnr);
    w.u8(rp.trip);
    if (rp.waterOn) { w.u8(rp.waterErr); w.u16(rp.distMm); w.u16((uint16_t)rp.levelMm); w.u16(rp.battMv); }
    uint8_t out[MAX_FRAME];
    size_t n = ep.seal(REPORT, id, w, out);
    if (n) tx->send(out, n);
    if (!waiting) { waiting = true; tries = 0; firstCtr = ep.counter(); }
    tries++;
    nextAt = now + tx->airtime(MAX_FRAME) * 2 + 800 + jitter(tx->airtime(MAX_FRAME) * 4 * (tries + 1));
  }

  Ep ep;
  Transport* tx = nullptr;
  NodeHost* host = nullptr;
  NodeInfo info;
  uint8_t id = 0, tries = 0, gwSess[6] = {0}, gwMac[3] = {0};
  bool joinedFlag = false, everHeard = false, waiting = false, acked = false, fast = false;
  int8_t lastRssi = 0, lastSnr = 0;
  uint32_t chal = 0, gwCtr = 0, cmdSeq = 0, joinCtr = 0, firstCtr = 0;
  uint32_t nextAt = 0, joinWait = 3000, lastHeard = 0;
};

// ======================= gateway side =======================
class GatewayHost {
 public:
  virtual void onNodeUp(uint8_t id) = 0;                       // joined (info is valid)
  virtual void onNodeDown(uint8_t id) = 0;
  virtual void onReport(uint8_t id) = 0;
  virtual void onCommandDone(uint8_t id, const Command& c, bool ok) = 0;
  virtual void onDuplicateId(uint8_t id) = 0;                  // two boards use the same node number
};

struct NodeState {
  bool online = false, used = false, hasPending = false;
  uint8_t mac[3] = {0}, sess[6] = {0};
  uint32_t chal = 0, ctr = 0, lastSeen = 0;
  uint8_t pMac[3] = {0}, pSess[6] = {0};
  uint32_t pChal = 0;
  NodeInfo info, pInfo;
  Report rep;
  int8_t rssi = 0, snr = 0;                                    // how well the gateway hears the node
};

class GatewayLink {
 public:
  static const uint8_t TRIES = 7, QUEUE = 24;

  void begin(const uint8_t key[16], const uint8_t mac[3], Transport* t, GatewayHost* h) {
    ep.init(key, mac);
    tx = t; host = h;
    for (NodeState& n : nodes) n = NodeState();
    outN = cmdN = 0;
    cmdSeq = 0;
  }

  const NodeState& node(uint8_t id) const { return nodes[id - 1]; }
  uint32_t replaced() const { return replacedN; }              // commands overtaken by a newer one while still waiting
  static bool validId(int id) { return id >= 1 && id <= MAX_NODES; }
  void forget(uint8_t id) {
    uint8_t k = 0;
    for (uint8_t i = 0; i < cmdN; i++) if (cmds[i].id != id) cmds[k++] = cmds[i];
    cmdN = k;
    nodes[id - 1] = NodeState();
  }

  /** Queues a command. A newer command for the same relay replaces one that is still waiting. */
  bool command(uint8_t id, const Command& c, uint32_t now) {
    if (!validId(id) || !nodes[id - 1].online) return false;
    for (uint8_t i = 0; i < cmdN; i++)
      if (!cmds[i].tries && cmds[i].id == id && cmds[i].c.op == c.op && cmds[i].c.ch == c.ch) { cmds[i].c = c; replacedN++; return true; }
    if (cmdN >= QUEUE) return false;
    cmds[cmdN] = {id, c, 0, 0, now};
    cmdN++;
    return true;
  }

  void loop(uint32_t now) {
    for (uint8_t i = 0; i < MAX_NODES; i++) {
      NodeState& n = nodes[i];
      if (n.online && now - n.lastSeen > n.info.interval * 3000UL + 20000) {
        n.online = false;
        failCommands(i + 1);
        host->onNodeDown(i + 1);
      }
    }
    if (!tx->ready()) return;
    if (outN) {                                                // answers first: the node is waiting for them
      if (!due(now, out[0].at)) return;
      if (!tx->channelFree()) { out[0].at = now + 20; return; }
      tx->send(out[0].b, out[0].n);
      for (uint8_t i = 1; i < outN; i++) out[i - 1] = out[i];
      outN--;
      return;
    }
    if (!cmdN || !due(now, cmds[0].at)) return;
    Cmd& q = cmds[0];
    if (q.tries >= TRIES) {
      Cmd failed = q;
      popCommand();
      host->onCommandDone(failed.id, failed.c, false);
      return;
    }
    if (!tx->channelFree()) { q.at = now + 20 + jitter(100); return; }
    if (!q.seq) q.seq = ++cmdSeq;
    Writer w;
    w.u32(nodes[q.id - 1].chal);
    w.u32(q.seq);
    w.u8(q.c.op); w.u8(q.c.ch); w.u8(q.c.val);
    uint8_t b[MAX_FRAME];
    size_t n = ep.seal(CMD, q.id, w, b);
    if (n) tx->send(b, n);
    q.tries++;
    q.at = now + tx->airtime(MAX_FRAME) * 2 + 500 + jitter(tx->airtime(MAX_FRAME) * (q.tries + 1));
  }

  void onFrame(const uint8_t* buf, size_t len, int rssiDbm, int snrDb, uint32_t now) {
    Frame f;
    if (len < 3 || !validId(buf[2]) || (buf[1] != JOIN && buf[1] != REPORT) || !ep.open(buf, len, f)) return;
    NodeState& n = nodes[f.id - 1];
    Reader r(f.pt, f.n);
    if (f.type == JOIN) {
      if (n.online && memcmp(n.mac, f.mac, 3)) { host->onDuplicateId(f.id); return; }
      NodeInfo in;
      in.relayCount = r.u8();
      for (uint8_t& p : in.pins) p = r.u8();
      in.interval = r.u16();
      for (char& c : in.fw) c = (char)r.u8();
      in.fw[sizeof(in.fw) - 1] = 0;
      if (!r.ok || in.relayCount > MAX_CH || in.interval < 5) return;
      // Not trusted yet (could be a recording): the current session stays valid until the
      // sender proves it is live by using the new challenge in a REPORT.
      n.pInfo = in;
      memcpy(n.pMac, f.mac, 3);
      memcpy(n.pSess, f.sess, 6);
      n.pChal = random32();
      n.hasPending = true;
      Writer w;
      w.u32(f.ctr);
      w.u32(n.pChal);
      w.raw(f.sess, 6);
      answer(WELCOME, f.id, w, now);
      return;
    }
    uint32_t c = r.u32();
    bool up = false;
    if (n.hasPending && c == n.pChal && !memcmp(f.sess, n.pSess, 6) && !memcmp(f.mac, n.pMac, 3)) {
      restartCommands(f.id);
      n.info = n.pInfo;
      memcpy(n.mac, n.pMac, 3);
      memcpy(n.sess, n.pSess, 6);
      n.chal = n.pChal;
      n.ctr = 0;
      n.used = up = true;
      n.hasPending = false;
    }
    if (!n.used || c != n.chal || memcmp(f.sess, n.sess, 6) || memcmp(f.mac, n.mac, 3) || f.ctr <= n.ctr) return;
    Report rp;
    rp.uptime = r.u32();
    uint8_t fl = r.u8();
    rp.sensorOn = fl & 1; rp.sensorOk = fl & 2;
    rp.t10 = (int16_t)r.u16();
    rp.h10 = r.u16();
    rp.mask = r.u16();
    uint32_t done = r.u32();
    rp.rssi = (int8_t)r.u8();
    rp.snr = (int8_t)r.u8();
    rp.trip = r.u8();
    if (fl & 4) {
      rp.waterOn = true; rp.waterNear = fl & 8;
      rp.waterErr = r.u8(); rp.distMm = r.u16(); rp.levelMm = (int16_t)r.u16(); rp.battMv = r.u16();
    }
    if (!r.ok) return;
    n.ctr = f.ctr;
    n.rep = rp;
    n.lastSeen = now;
    n.rssi = rssiDbm < -128 ? -128 : rssiDbm > 0 ? 0 : rssiDbm;
    n.snr = snrDb;
    if (!n.online) up = true;
    n.online = true;
    Writer w;
    w.u32(n.chal);
    w.u32(f.ctr);
    answer(ACK, f.id, w, now);
    if (up) host->onNodeUp(f.id);
    host->onReport(f.id);
    if (cmdN && cmds[0].id == f.id && cmds[0].seq && done >= cmds[0].seq) {
      Cmd ok = cmds[0];
      popCommand();
      host->onCommandDone(ok.id, ok.c, true);
    }
  }

 private:
  struct Out { uint8_t b[MAX_FRAME]; size_t n; uint32_t at; };
  struct Cmd { uint8_t id; Command c; uint32_t seq; uint8_t tries; uint32_t at; };

  void answer(uint8_t type, uint8_t id, const Writer& w, uint32_t now) {
    if (outN >= 4) return;                                     // node will ask again
    size_t n = ep.seal(type, id, w, out[outN].b);
    if (!n) return;
    out[outN].n = n;
    out[outN].at = now + 40;                                   // give the node time to switch to receive
    outN++;
  }
  void popCommand() {
    for (uint8_t i = 1; i < cmdN; i++) cmds[i - 1] = cmds[i];
    cmdN--;
  }
  void failCommands(uint8_t id) {
    Cmd gone[QUEUE];
    uint8_t k = 0, g = 0;
    for (uint8_t i = 0; i < cmdN; i++) if (cmds[i].id == id) gone[g++] = cmds[i]; else cmds[k++] = cmds[i];
    cmdN = k;
    for (uint8_t i = 0; i < g; i++) host->onCommandDone(id, gone[i].c, false);
  }
  // The node joined again: send unconfirmed commands anew, but never repeat a reboot that caused this.
  void restartCommands(uint8_t id) {
    uint8_t k = 0;
    for (uint8_t i = 0; i < cmdN; i++) {
      Cmd c = cmds[i];
      if (c.id == id && c.tries) {
        if (c.c.op == OP_REBOOT) continue;
        c.tries = 0;
        c.seq = 0;
      }
      cmds[k++] = c;
    }
    cmdN = k;
  }

  Endpoint ep;
  Transport* tx = nullptr;
  GatewayHost* host = nullptr;
  NodeState nodes[MAX_NODES];
  Out out[4];
  Cmd cmds[QUEUE];
  uint8_t outN = 0, cmdN = 0;
  uint32_t cmdSeq = 0, replacedN = 0;
};

}  // namespace lora
