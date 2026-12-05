// Host tests for fxsniff.h (layer: host). Build & run: firmware/xiao-sniffer/scripts/host_test.sh
#include <stdio.h>
#include <string>
#include <vector>
#include "../xiao_sniffer/fxsniff.h"

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

using fx::Kind;
using fx::Token;

static std::string frame(const std::string &payload) {
  unsigned sum = 0x03;
  for (char c : payload) sum += (unsigned char)c;
  char hex[3];
  snprintf(hex, sizeof hex, "%02X", sum & 0xFF);
  return std::string("\x02") + payload + "\x03" + hex;
}

// Feeds bytes 1 ms apart; returns all tokens.
static std::vector<Token> run(fx::FrameDecoder &d, const std::string &bytes, uint32_t &t, uint32_t step = 1) {
  std::vector<Token> out;
  static Token tk[2];
  for (unsigned char c : bytes) {
    int n = d.feed(c, t, tk);
    for (int i = 0; i < n; i++) out.push_back(tk[i]);
    t += step;
  }
  return out;
}

static void test_repo_vectors() {
  // Exact requests captured/used on hardware (docs/modules/fx3u-programming-protocol.md).
  const char *vec[] = {"\x02" "0008003" "\x03" "5E", "\x02" "000A003" "\x03" "67",
                       "\x02" "010C804" "\x03" "73", "\x02" "E01805CFE" "\x03" "14"};
  fx::FrameDecoder d;
  uint32_t t = 0;
  for (const char *v : vec) {
    auto toks = run(d, v, t);
    CHECK(toks.size() == 1);
    CHECK(toks[0].kind == Kind::Frame);
    CHECK(frame(toks[0].payload) == v);  // our builder agrees with the hardware checksum
  }
  Token tk;
  strcpy(tk.payload, "010C804"); tk.len = 7; tk.kind = Kind::Frame;
  fx::Request r = fx::decode_request(tk);
  CHECK(r.cmd == fx::Cmd::DevRead && r.addr == 0x10C8 && r.count == 4);
  strcpy(tk.payload, "E01805CFE"); tk.len = 9;
  r = fx::decode_request(tk);
  CHECK(r.cmd == fx::Cmd::ExtRead && r.addr == 0x1805C && r.count == 0xFE);
}

static void test_control_and_errors() {
  fx::FrameDecoder d;
  uint32_t t = 0;
  auto toks = run(d, "\x05\x06\x15", t);
  CHECK(toks.size() == 3 && toks[0].kind == Kind::Enq && toks[1].kind == Kind::Ack && toks[2].kind == Kind::Nak);

  std::string bad = frame("0008003");
  bad[bad.size() - 1] = bad[bad.size() - 1] == '0' ? '1' : '0';
  toks = run(d, bad, t);
  CHECK(toks.size() == 1 && toks[0].kind == Kind::BadFrame && toks[0].payload[0] == 0);

  toks = run(d, "Z", t);
  CHECK(toks.size() == 1 && toks[0].kind == Kind::Noise && toks[0].noise == 'Z');

  // Parity bit set by a mis-configured UART (8N1 view of 7E1) is masked.
  std::string f = frame("000A003"), p;
  for (unsigned char c : f) p.push_back((char)(c | 0x80));
  toks = run(d, p, t);
  CHECK(toks.size() == 1 && toks[0].kind == Kind::Frame && std::string(toks[0].payload) == "000A003");
}

static void test_timeout_and_resync() {
  fx::FrameDecoder d;
  uint32_t t = 0;
  auto toks = run(d, "\x02" "0008", t);
  CHECK(toks.empty());
  t += 200;  // gap > 50 ms, then a complete ENQ: both BAD and ENQ must come out
  toks = run(d, "\x05", t);
  CHECK(toks.size() == 2 && toks[0].kind == Kind::BadFrame && toks[0].gap && toks[0].len == 4 && toks[1].kind == Kind::Enq);

  toks = run(d, "\x02" "00", t);
  Token tk;
  CHECK(!d.flush(t, tk));
  CHECK(d.flush(t + 100, tk) && tk.kind == Kind::BadFrame && tk.len == 2);

  // STX inside a frame restarts it (lost ETX).
  toks = run(d, std::string("\x02" "12") + frame("000A003"), t);
  CHECK(toks.size() == 1 && toks[0].kind == Kind::Frame && std::string(toks[0].payload) == "000A003");

  // STX in the checksum position: BAD now, and the following frame is not lost.
  toks = run(d, std::string("\x02" "0008003" "\x03" "5") + frame("000A003"), t);
  CHECK(toks.size() == 2 && toks[0].kind == Kind::BadFrame && !toks[0].gap && toks[1].kind == Kind::Frame &&
        std::string(toks[1].payload) == "000A003");

  // Overflow.
  toks = run(d, frame(std::string(700, 'A')), t);
  CHECK(toks.size() == 1 && toks[0].kind == Kind::BadFrame);
}

static Token tok(const std::string &payload, uint32_t t) {
  Token tk;
  tk.kind = Kind::Frame;
  tk.len = (uint16_t)payload.size();
  memcpy(tk.payload, payload.data(), payload.size());
  tk.payload[payload.size()] = 0;
  tk.t_ms = t;
  return tk;
}

static void test_pairing() {
  static fx::Pairer p;  // large object: keep off the stack
  p.on_request(tok("010C804", 10));
  int slot = p.on_response(tok("7B000000", 30));  // D100=123, D101=0
  CHECK(slot >= 0);
  const fx::CacheEntry &e = p.entry((uint8_t)slot);
  CHECK(e.addr == 0x10C8 && e.count == 4 && e.data[0] == 0x7B && e.data[1] == 0);
  uint32_t idx = 0;
  const fx::Area *a = fx::area_for(e.addr, idx);
  CHECK(a && std::string(a->name) == "D" && idx == 100);
  CHECK(fx::area_for(0x0080, idx) && idx == 0);
  CHECK(fx::area_for(0x00A1, idx) && std::string(fx::area_for(0x00A1, idx)->name) == "Y" && idx == 8);

  // Same address again reuses the slot.
  p.on_request(tok("010C804", 100));
  CHECK(p.on_response(tok("7C000000", 120)) == slot && p.entry((uint8_t)slot).data[0] == 0x7C && p.entry((uint8_t)slot).hits == 2);

  // Response without a request; response too late; wrong length.
  uint32_t un = p.stats().unpaired_responses;
  CHECK(p.on_response(tok("00", 200)) == -1 && p.stats().unpaired_responses == un + 1);
  p.on_request(tok("0008003", 300));
  CHECK(p.on_response(tok("000000", 300 + fx::kPairWindowMs + 5)) == -1);
  CHECK(p.stats().expired_requests >= 1);
  p.on_request(tok("0008003", 3000));
  CHECK(p.on_response(tok("0000", 3010)) == -1);

  // Large extended read: paired, counted, not cached.
  uint32_t big = p.stats().uncached_large;
  p.on_request(tok("E01805CFE", 4000));
  CHECK(p.on_response(tok(std::string(0xFE * 2, 'F'), 4100)) == -1 && p.stats().uncached_large == big + 1);

  // Non-read commands (e.g. E1 write, STOP/RUN) never create a pending request.
  uint32_t paired = p.stats().paired;
  p.on_request(tok("E72560", 5000));
  CHECK(p.on_response(tok("00", 5010)) == -1 && p.stats().paired == paired);
}

static void test_baud_hunter() {
  fx::BaudHunter h(1000, 8);
  CHECK(h.baud() == 9600);
  for (int i = 0; i < 20; i++) h.on_bad();
  CHECK(!h.tick(500));
  CHECK(h.tick(1000) && h.baud() == 19200);
  for (int i = 0; i < 20; i++) h.on_bad();
  h.on_good();  // one valid token pins the rate
  CHECK(!h.tick(2000) && h.baud() == 19200);
  CHECK(!h.tick(3000));  // silence is not a reason to switch
  h.set_index(4);
  for (int i = 0; i < 9; i++) h.on_bad();
  CHECK(h.tick(4000) && h.baud() == 9600);  // wraps around
}

int main() {
  test_repo_vectors();
  test_control_and_errors();
  test_timeout_and_resync();
  test_pairing();
  test_baud_hunter();
  printf("%s: %d checks, %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
  return failures ? 1 : 0;
}
