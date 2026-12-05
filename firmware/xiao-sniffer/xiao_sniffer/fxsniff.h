// fxsniff.h — pure C++ (no Arduino) decoder for passive sniffing of the Mitsubishi FX
// programming-port protocol ("FX-232AW" / Programming Communication).
//
// Framing evidence: own measurements (confirmed on FX3U CPU 3.11):
//   ENQ 0x05 -> ACK 0x06 | NAK 0x15
//   STX 0x02 | ASCII payload | ETX 0x03 | 2 ASCII-HEX checksum (sum of payload+ETX & 0xFF)
//   device read   request: "0" AAAA(4 hex) CC(2 hex count)   -> response: 2*CC hex chars
//   extended read request: "E0" AAAAA(5 hex) CC(2 hex)       -> response: 2*CC hex chars
// Bytes are 7-bit (7E1); the UART strips parity, we additionally mask 0x7F.
//
// This file must compile with plain g++ (host tests) — keep it free of Arduino headers.
#pragma once
#include <stdint.h>
#include <string.h>

namespace fx {

enum class Kind : uint8_t { Enq, Ack, Nak, Frame, BadFrame, Noise };

inline const char *kind_name(Kind k) {
  switch (k) {
    case Kind::Enq: return "ENQ";
    case Kind::Ack: return "ACK";
    case Kind::Nak: return "NAK";
    case Kind::Frame: return "FRAME";
    case Kind::BadFrame: return "BAD";
    default: return "NOISE";
  }
}

static const uint16_t kMaxPayload = 600;  // E1 write of 254 B = 2+5+2+508 = 517 chars
static const uint32_t kInterByteTimeoutMs = 50;

struct Token {
  Kind kind = Kind::Noise;
  uint8_t noise = 0;              // the offending byte for Kind::Noise
  bool gap = false;               // BadFrame caused by an inter-byte gap (not evidence of a wrong baud)
  uint16_t len = 0;               // payload length (Frame/BadFrame)
  char payload[kMaxPayload + 1];  // NUL-terminated ASCII payload (Frame only)
  uint32_t t_ms = 0;              // time of the last byte
};

inline int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Parses `n` hex chars at s. Returns -1 on invalid char.
inline long parse_hex(const char *s, int n) {
  long v = 0;
  for (int i = 0; i < n; i++) {
    int h = hexval(s[i]);
    if (h < 0) return -1;
    v = (v << 4) | h;
  }
  return v;
}

// Byte-stream tokenizer. feed() writes 0..2 completed tokens to out[] and returns how many:
// a timed-out partial frame (BadFrame) may be followed by a token started by the same byte.
class FrameDecoder {
 public:
  void reset() { state_ = Idle; len_ = 0; sum_ = 0; overflow_ = false; }

  int feed(uint8_t raw, uint32_t t_ms, Token out[2]) {
    uint8_t b = raw & 0x7F;
    int n = 0;
    // A gap inside a frame means we lost sync: report what we had as BAD and restart.
    if (state_ != Idle && (uint32_t)(t_ms - last_ms_) > kInterByteTimeoutMs) {
      out[0] = Token();
      out[0].kind = Kind::BadFrame;
      out[0].gap = true;
      out[0].len = len_;
      out[0].t_ms = last_ms_;
      out[0].payload[0] = 0;
      n = 1;
      reset();
    }
    last_ms_ = t_ms;
    if (step(b, t_ms, out[n])) n++;
    return n;
  }

  // Call periodically: closes a frame that stopped mid-way (no further bytes arrive).
  bool flush(uint32_t now, Token &out) {
    if (state_ == Idle || (uint32_t)(now - last_ms_) <= kInterByteTimeoutMs) return false;
    out = Token();
    out.kind = Kind::BadFrame;
    out.gap = true;
    out.len = len_;
    out.t_ms = last_ms_;
    out.payload[0] = 0;
    reset();
    return true;
  }

 private:
  enum State { Idle, InFrame, Sum1, Sum2 };

  bool step(uint8_t b, uint32_t t_ms, Token &out) {
    switch (state_) {
      case Idle:
        if (b == 0x02) { state_ = InFrame; len_ = 0; sum_ = 0; overflow_ = false; return false; }
        out = Token();
        out.t_ms = t_ms;
        if (b == 0x05) out.kind = Kind::Enq;
        else if (b == 0x06) out.kind = Kind::Ack;
        else if (b == 0x15) out.kind = Kind::Nak;
        else { out.kind = Kind::Noise; out.noise = b; }
        out.payload[0] = 0;
        return true;
      case InFrame:
        if (b == 0x02) { len_ = 0; sum_ = 0; overflow_ = false; return false; }  // resync on STX
        sum_ += b;
        if (b == 0x03) { state_ = Sum1; return false; }
        if (len_ < kMaxPayload) buf_[len_++] = (char)b; else overflow_ = true;
        return false;
      case Sum1:
      case Sum2:
        if (b == 0x02) {  // STX where a checksum char belongs: report BAD, start the new frame
          out = Token();
          out.kind = Kind::BadFrame;
          out.len = len_;
          out.t_ms = t_ms;
          out.payload[0] = 0;
          state_ = InFrame; len_ = 0; sum_ = 0; overflow_ = false;
          return true;
        }
        if (state_ == Sum1) { c1_ = (char)b; state_ = Sum2; return false; }
        {
        int hi = hexval(c1_), lo = hexval((char)b);
        bool ok = !overflow_ && hi >= 0 && lo >= 0 && ((hi << 4) | lo) == (sum_ & 0xFF);
        out = Token();
        out.t_ms = t_ms;
        out.len = len_;
        out.kind = ok ? Kind::Frame : Kind::BadFrame;
        if (ok) { memcpy(out.payload, buf_, len_); }
        out.payload[ok ? len_ : 0] = 0;
        state_ = Idle;
        return true;
      }
    }
    return false;
  }

  State state_ = Idle;
  char buf_[kMaxPayload];
  uint16_t len_ = 0;
  uint8_t sum_ = 0;
  char c1_ = 0;
  bool overflow_ = false;
  uint32_t last_ms_ = 0;
};

// ---------------------------------------------------------------- request decoding
enum class Cmd : uint8_t { None, DevRead, ExtRead, Other };

struct Request {
  Cmd cmd = Cmd::None;
  uint32_t addr = 0;
  uint16_t count = 0;
};

inline Request decode_request(const Token &t) {
  Request r;
  if (t.kind != Kind::Frame || t.len == 0) return r;
  r.cmd = Cmd::Other;
  if (t.payload[0] == '0' && t.len == 7) {
    long a = parse_hex(t.payload + 1, 4), c = parse_hex(t.payload + 5, 2);
    if (a >= 0 && c > 0) { r.cmd = Cmd::DevRead; r.addr = (uint32_t)a; r.count = (uint16_t)c; }
  } else if (t.len == 9 && t.payload[0] == 'E' && t.payload[1] == '0') {
    long a = parse_hex(t.payload + 2, 5), c = parse_hex(t.payload + 7, 2);
    if (a >= 0 && c > 0) { r.cmd = Cmd::ExtRead; r.addr = (uint32_t)a; r.count = (uint16_t)c; }
  }
  return r;
}

// Response payload -> bytes. Returns number of bytes or -1 if not a valid data reply of `count`.
inline int decode_data(const Token &t, uint16_t count, uint8_t *dst, uint16_t cap) {
  if (t.kind != Kind::Frame || t.len != count * 2 || count > cap) return -1;
  for (uint16_t i = 0; i < count; i++) {
    long v = parse_hex(t.payload + 2 * i, 2);
    if (v < 0) return -1;
    dst[i] = (uint8_t)v;
  }
  return count;
}

// ---------------------------------------------------------------- transaction pairing
// Requests arrive on the PLC_RX channel (PC -> PLC), responses on PLC_TX (PLC -> PC).
// A response is paired with the latest unanswered request if it arrives within the window.
static const uint32_t kPairWindowMs = 1000;
static const uint16_t kCacheBytes = 64;   // larger reads are counted but not cached
static const uint8_t kCacheSlots = 48;

struct CacheEntry {
  bool used = false;
  uint32_t addr = 0;
  uint16_t count = 0;
  uint8_t data[kCacheBytes];
  uint32_t t_ms = 0;
  uint32_t hits = 0;
};

struct PairStats {
  uint32_t paired = 0, unpaired_responses = 0, expired_requests = 0, uncached_large = 0;
};

class Pairer {
 public:
  // Call for every token from PLC_RX (requests).
  void on_request(const Token &t) {
    Request r = decode_request(t);
    if (r.cmd == Cmd::DevRead || r.cmd == Cmd::ExtRead) {
      if (has_pending_) stats_.expired_requests++;
      pending_ = r; pending_t_ = t.t_ms; has_pending_ = true;
    }
  }

  // Call for every token from PLC_TX (responses). Returns slot index updated or -1.
  int on_response(const Token &t) {
    if (t.kind != Kind::Frame) return -1;
    if (!has_pending_ || (uint32_t)(t.t_ms - pending_t_) > kPairWindowMs) {
      if (has_pending_) { stats_.expired_requests++; has_pending_ = false; }
      stats_.unpaired_responses++;
      return -1;
    }
    has_pending_ = false;
    if (pending_.count > kCacheBytes) {
      if (t.len == pending_.count * 2) { stats_.paired++; stats_.uncached_large++; }
      else stats_.unpaired_responses++;
      return -1;
    }
    uint8_t tmp[kCacheBytes];
    if (decode_data(t, pending_.count, tmp, kCacheBytes) < 0) { stats_.unpaired_responses++; return -1; }
    stats_.paired++;
    if (pending_.cmd != Cmd::DevRead) return -1;  // only device-area reads are cached
    int slot = find_slot(pending_.addr, pending_.count);
    CacheEntry &e = cache_[slot];
    e.used = true; e.addr = pending_.addr; e.count = pending_.count;
    memcpy(e.data, tmp, pending_.count);
    e.t_ms = t.t_ms; e.hits++;
    return slot;
  }

  const CacheEntry &entry(uint8_t i) const { return cache_[i]; }
  const PairStats &stats() const { return stats_; }

 private:
  int find_slot(uint32_t addr, uint16_t count) {
    int oldest = 0;
    for (int i = 0; i < kCacheSlots; i++) {
      if (cache_[i].used && cache_[i].addr == addr && cache_[i].count == count) return i;
      if (!cache_[i].used) return i;
      if ((int32_t)(cache_[i].t_ms - cache_[oldest].t_ms) < 0) oldest = i;
    }
    cache_[oldest].hits = 0;
    return oldest;
  }

  Request pending_;
  uint32_t pending_t_ = 0;
  bool has_pending_ = false;
  CacheEntry cache_[kCacheSlots];
  PairStats stats_;
};

// ---------------------------------------------------------------- device naming
// Address map from fxplc, confirmed for X/Y/D reads in this repo (fx3u/client.py snapshot);
// M/T ranges are mapped but positive states are not yet hardware-confirmed (see toolchain doc).
struct Area { const char *name; uint32_t base; uint32_t bytes; bool bits; bool octal; };
static const Area kAreas[] = {
  {"X", 0x0080, 32, true, true},
  {"Y", 0x00A0, 32, true, true},
  {"T", 0x00C0, 32, true, false},   // timer contacts
  {"M", 0x0100, 192, true, false},
  {"TN", 0x0800, 512, false, false}, // timer current values (words)
  {"CN", 0x0A00, 400, false, false}, // 16-bit counter current values (words)
  {"D", 0x1000, 0x1000, false, false},
};

// Returns area for address or nullptr. `index` = first point/word number at addr.
inline const Area *area_for(uint32_t addr, uint32_t &index) {
  for (const Area &a : kAreas) {
    if (addr >= a.base && addr < a.base + a.bytes) {
      uint32_t off = addr - a.base;
      index = a.bits ? off * 8 : off / 2;
      return &a;
    }
  }
  return nullptr;
}

// ---------------------------------------------------------------- baud hunting
// GX starts at 9600 and may negotiate 115200 (docs/modules/fx3u-programming-protocol.md).
// Switch only when traffic exists but nothing decodes; any valid token pins the current rate.
static const uint32_t kBauds[] = {9600, 19200, 38400, 57600, 115200};
static const uint8_t kBaudCount = sizeof(kBauds) / sizeof(kBauds[0]);

class BaudHunter {
 public:
  explicit BaudHunter(uint32_t window_ms = 1500, uint16_t min_bad = 8) : window_(window_ms), min_bad_(min_bad) {}
  uint32_t baud() const { return kBauds[idx_]; }
  void set_index(uint8_t i) { idx_ = i % kBaudCount; good_ = bad_ = 0; }
  void on_good() { good_++; }
  void on_bad() { bad_++; }  // BadFrame, Noise, UART framing/parity error
  // Returns true if the caller must re-open the UARTs at baud().
  bool tick(uint32_t now) {
    if ((uint32_t)(now - start_) < window_) return false;
    bool sw = good_ == 0 && bad_ >= min_bad_;
    if (sw) idx_ = (idx_ + 1) % kBaudCount;
    good_ = bad_ = 0;
    start_ = now;
    return sw;
  }
 private:
  uint32_t window_;
  uint16_t min_bad_;
  uint8_t idx_ = 0;
  uint32_t good_ = 0, bad_ = 0, start_ = 0;
};

}  // namespace fx
