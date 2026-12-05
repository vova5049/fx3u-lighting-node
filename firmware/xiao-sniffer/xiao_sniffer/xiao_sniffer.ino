// xiao_sniffer — passive, RX-only sniffer of the FX3U programming port on Seeed XIAO ESP32-C6.
//
// Iteration 1 (docs/modules/xiao-bridge/README.md, decisions D1–D5, D9):
//   * two UART receivers on the logic side of the SN65HVD32 transceiver:
//       D1 / GPIO1  <- net D (pin 3)  = PLC TX  (responses)
//       D2 / GPIO2  <- net R (pin 2)  = PLC RX  (requests from the SC-09 client)
//   * no transmit path to the PLC: no wire (hardware) + no TX routing (checked at boot, see below);
//   * decoded frames are exposed read-only over Wi-Fi (HTTP JSON; optional TCP text mirror).
//
// UART0 caveat: core 3.3.12 main.cpp calls Serial0.setPins(SOC_RX0, SOC_TX0) before
// setup(), so begin(..., txPin=-1) on UART0 routes U0TXD to GPIO16 (D6). We therefore reset GPIO16
// after begin() and verify the GPIO output-enable register; on any mismatch the firmware halts
// before starting UARTs' consumers and Wi-Fi. D6 is also physically unconnected.

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include "driver/gpio.h"
#include "soc/gpio_reg.h"
#include "fxsniff.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy secrets.example.h to secrets.h and set WIFI_SSID / WIFI_PASS (secrets.h is git-ignored)"
#endif

// ------------------------------------------------------------------ configuration
#ifndef FX_BUILD_ID
#define FX_BUILD_ID "dev"
#endif
#ifndef FX_ENABLE_TX
#define FX_ENABLE_TX 0
#endif
static_assert(FX_ENABLE_TX == 0, "Iteration 1 is RX-only: transmit to the PLC is forbidden (README D5)");
#if !ARDUINO_USB_CDC_ON_BOOT
#error "Build with CDCOnBoot=cdc: otherwise Serial == Serial0 (the UART used for sniffing)"
#endif

#ifndef FX_PIN_PLC_TX  // receives what the PLC transmits
#define FX_PIN_PLC_TX D1
#endif
#ifndef FX_PIN_PLC_RX  // receives what the PLC receives (requests)
#define FX_PIN_PLC_RX D2
#endif
#ifndef FX_RX_INVERT  // set to 1 only if measurement P5/P6 shows idle-low logic
#define FX_RX_INVERT 0
#endif
#ifndef FX_FIXED_BAUD  // 0 = auto-hunt over 9600..115200 (7E1); otherwise fixed rate
#define FX_FIXED_BAUD 0
#endif
#ifndef FX_WIFI_TX_POWER  // lower TX power = lower current peaks (power budget, podlaczenie.md §3.5)
#define FX_WIFI_TX_POWER WIFI_POWER_8_5dBm
#endif
#ifndef FX_HOSTNAME
#define FX_HOSTNAME "fx3u-sniffer"
#endif
#ifndef FX_ENABLE_TCP  // unauthenticated text mirror; off by default
#define FX_ENABLE_TCP 0
#endif
static const uint16_t kTcpPort = 2323;
static const gpio_num_t kUart0DefaultTx = GPIO_NUM_16;  // D6

// ------------------------------------------------------------------ state (guarded by gLock)
enum Ch : uint8_t { CH_PLC_TX = 0, CH_PLC_RX = 1 };
static const char *kChName[2] = {"plc_tx", "plc_rx"};

struct ChStats {
  uint32_t bytes = 0, frames_ok = 0, bad = 0, bad_gap = 0, noise = 0, enq = 0, ack = 0, nak = 0, uart_err = 0;
  uint32_t last_ms = 0;
};

struct Rec {  // compact copy of a token for the ring buffer
  uint32_t seq, t_ms;
  uint8_t ch;
  fx::Kind kind;
  uint16_t len;
  char text[49];  // payload prefix (or noise byte as hex), JSON-safe
};

static HardwareSerial &uartTx = Serial0;  // UART0 remapped: RX on D1; TX detached after begin()
static HardwareSerial &uartRx = Serial1;  // UART1:          RX on D2, TX never assigned
static SemaphoreHandle_t gLock;
static fx::FrameDecoder dec[2];
static fx::Pairer pairer;
static fx::BaudHunter hunter;
static ChStats st[2];
static volatile uint32_t uartErrIsr[2];
static uint32_t uartErrSeen[2];
static const uint16_t kRing = 128;
static Rec ring[kRing];
static uint32_t seq = 0;
static uint32_t tcpDropped = 0;
static WebServer http(80);
#if FX_ENABLE_TCP
static WiFiServer tcp(kTcpPort);
static WiFiClient tcpClient;
#endif
static fx::Token tk[2];  // used only by the reader task

static void onErrTx(hardwareSerial_error_t) { uartErrIsr[CH_PLC_TX] = uartErrIsr[CH_PLC_TX] + 1; }  // uart event task
static void onErrRx(hardwareSerial_error_t) { uartErrIsr[CH_PLC_RX] = uartErrIsr[CH_PLC_RX] + 1; }

static void haltForever(const char *why) {
  for (;;) {
    Serial.printf("[HALT] %s — sniffer not started\n", why);
    delay(5000);
  }
}

static void rxPinPassive(int pin) {
  // core enables an RX pull-up by default; keep the tap high-impedance
  gpio_num_t g = (gpio_num_t)digitalPinToGPIONumber(pin);
  gpio_pullup_dis(g);
  gpio_pulldown_dis(g);
}

static void detachUart0Tx() {
  gpio_reset_pin(kUart0DefaultTx);  // back to plain GPIO, output disabled
  gpio_set_direction(kUart0DefaultTx, GPIO_MODE_INPUT);
}

// Real self-check: none of the pins we touch may have its output driver enabled.
static void verifyNoOutputs() {
  uint32_t oe = REG_READ(GPIO_ENABLE_REG);
  int pins[3] = {digitalPinToGPIONumber(FX_PIN_PLC_TX), digitalPinToGPIONumber(FX_PIN_PLC_RX), kUart0DefaultTx};
  Serial.printf("[boot] GPIO_ENABLE=0x%08lx\n", (unsigned long)oe);
  for (int p : pins) {
    if (oe & (1UL << p)) {
      char why[64];
      snprintf(why, sizeof why, "output enabled on GPIO%d", p);
      haltForever(why);
    }
  }
}

static void openUarts(uint32_t baud) {
  uartTx.setRxBufferSize(4096);
  uartRx.setRxBufferSize(4096);
  uartTx.begin(baud, SERIAL_7E1, FX_PIN_PLC_TX, -1, FX_RX_INVERT);
  uartRx.begin(baud, SERIAL_7E1, FX_PIN_PLC_RX, -1, FX_RX_INVERT);
  detachUart0Tx();
  rxPinPassive(FX_PIN_PLC_TX);
  rxPinPassive(FX_PIN_PLC_RX);
  uartTx.onReceiveError(onErrTx);
  uartRx.onReceiveError(onErrRx);
  Serial.printf("[uart] %lu 7E1 invert=%d\n", (unsigned long)baud, FX_RX_INVERT);
}

// ------------------------------------------------------------------ reader task
static void record(uint8_t ch, const fx::Token &t) {  // caller holds gLock
  ChStats &s = st[ch];
  s.last_ms = t.t_ms;
  switch (t.kind) {
    case fx::Kind::Frame: s.frames_ok++; hunter.on_good(); break;  // only checksum-valid frames pin the rate
    case fx::Kind::Enq: s.enq++; break;  // single bytes: 3/128 chance of a lucky match at a wrong rate
    case fx::Kind::Ack: s.ack++; break;
    case fx::Kind::Nak: s.nak++; break;
    case fx::Kind::BadFrame:
      if (t.gap) s.bad_gap++; else { s.bad++; hunter.on_bad(); }
      break;
    default: s.noise++; hunter.on_bad(); break;
  }
  Rec &r = ring[seq % kRing];
  r.seq = seq++;
  r.t_ms = t.t_ms;
  r.ch = ch;
  r.kind = t.kind;
  r.len = t.len;
  if (t.kind == fx::Kind::Noise) snprintf(r.text, sizeof r.text, "%02X", t.noise);
  else snprintf(r.text, sizeof r.text, "%s", t.payload);
  for (char *p = r.text; *p; p++)  // JSON/text safe: frames are ASCII but not guaranteed printable
    if (*p < 0x20 || *p > 0x7E || *p == '"' || *p == '\\') *p = '.';

  if (ch == CH_PLC_RX) pairer.on_request(t);
  else pairer.on_response(t);

#if FX_ENABLE_TCP
  if (tcpClient && tcpClient.connected()) {  // never block the reader on a slow client
    char line[96];
    int n = snprintf(line, sizeof line, "%lu %s %s %s\n", (unsigned long)t.t_ms, kChName[ch], fx::kind_name(t.kind), r.text);
    if (n > 0 && tcpClient.availableForWrite() >= n) tcpClient.write((const uint8_t *)line, n);
    else tcpDropped++;
  }
#endif
}

static void pump(HardwareSerial &u, uint8_t ch) {
  uint8_t buf[128];
  for (int guard = 0; guard < 8; guard++) {
    int avail = u.available();
    if (avail <= 0) break;
    int n = u.read(buf, avail < (int)sizeof buf ? avail : sizeof buf);
    uint32_t now = millis();  // taken per read batch in a 1 ms task: gap timing is real
    xSemaphoreTake(gLock, portMAX_DELAY);
    st[ch].bytes += n;
    for (int i = 0; i < n; i++) {
      int k = dec[ch].feed(buf[i], now, tk);
      for (int j = 0; j < k; j++) record(ch, tk[j]);
    }
    xSemaphoreGive(gLock);
  }
  xSemaphoreTake(gLock, portMAX_DELAY);
  if (u.available() == 0 && dec[ch].flush(millis(), tk[0])) record(ch, tk[0]);  // only when truly idle
  uint32_t e = uartErrIsr[ch];
  while (uartErrSeen[ch] != e) { uartErrSeen[ch]++; st[ch].uart_err++; hunter.on_bad(); }
  xSemaphoreGive(gLock);
}

static void readerTask(void *) {
  for (;;) {
    // Both channels every tick: request (plc_rx) is processed in the same 1 ms window as the start
    // of the reply, and a reply takes >= 1 ms/byte at 9600 or ~0.09 ms/byte at 115200.
    pump(uartRx, CH_PLC_RX);
    pump(uartTx, CH_PLC_TX);
#if FX_FIXED_BAUD == 0
    xSemaphoreTake(gLock, portMAX_DELAY);
    bool sw = hunter.tick(millis());
    uint32_t b = hunter.baud();
    if (sw) { dec[0].reset(); dec[1].reset(); }
    xSemaphoreGive(gLock);
    if (sw) {
      uartTx.updateBaudRate(b);
      uartRx.updateBaudRate(b);
      Serial.printf("[uart] hunt -> %lu\n", (unsigned long)b);
    }
#endif
    vTaskDelay(1);
  }
}

// ------------------------------------------------------------------ HTTP (read-only)
static void handleStatus() {
  xSemaphoreTake(gLock, portMAX_DELAY);
  const fx::PairStats p = pairer.stats();
  ChStats c[2] = {st[0], st[1]};
  uint32_t baud = hunter.baud(), dropped = tcpDropped;
  xSemaphoreGive(gLock);
  String s;
  s.reserve(1000);
  s += "{\"build\":\"" FX_BUILD_ID "\",\"mode\":\"rx-only\",\"uptime_ms\":";
  s += millis();
  s += ",\"baud\":";
  s += baud;
  s += ",\"baud_auto\":";
  s += FX_FIXED_BAUD == 0 ? "true" : "false";
  s += ",\"wifi_rssi\":";
  s += WiFi.RSSI();
  s += ",\"free_heap\":";
  s += ESP.getFreeHeap();
  s += ",\"tcp_dropped\":";
  s += dropped;
  s += ",\"channels\":{";
  for (int ch = 0; ch < 2; ch++) {
    char buf[300];
    snprintf(buf, sizeof buf,
             "%s\"%s\":{\"bytes\":%lu,\"frames_ok\":%lu,\"bad_frames\":%lu,\"gap_frames\":%lu,\"noise\":%lu,"
             "\"enq\":%lu,\"ack\":%lu,\"nak\":%lu,\"uart_errors\":%lu,\"last_ms\":%lu}",
             ch ? "," : "", kChName[ch], (unsigned long)c[ch].bytes, (unsigned long)c[ch].frames_ok,
             (unsigned long)c[ch].bad, (unsigned long)c[ch].bad_gap, (unsigned long)c[ch].noise,
             (unsigned long)c[ch].enq, (unsigned long)c[ch].ack, (unsigned long)c[ch].nak,
             (unsigned long)c[ch].uart_err, (unsigned long)c[ch].last_ms);
    s += buf;
  }
  char buf[200];
  snprintf(buf, sizeof buf,
           "},\"pairing\":{\"paired\":%lu,\"unpaired_responses\":%lu,\"expired_requests\":%lu,"
           "\"uncached_large\":%lu}}",
           (unsigned long)p.paired, (unsigned long)p.unpaired_responses, (unsigned long)p.expired_requests,
           (unsigned long)p.uncached_large);
  s += buf;
  http.send(200, "application/json", s);
}

static void handleFrames() {
  uint32_t since = http.hasArg("since") ? strtoul(http.arg("since").c_str(), nullptr, 10) : 0;
  String s;
  s.reserve(kRing * 120);
  xSemaphoreTake(gLock, portMAX_DELAY);  // short: copies text only, no network I/O under the lock
  uint32_t first = seq > kRing ? seq - kRing : 0;
  if (since < first) since = first;
  s = "{\"next\":";
  s += seq;
  s += ",\"frames\":[";
  for (uint32_t i = since; i < seq; i++) {
    const Rec &r = ring[i % kRing];
    char buf[140];
    snprintf(buf, sizeof buf, "%s{\"seq\":%lu,\"t_ms\":%lu,\"ch\":\"%s\",\"kind\":\"%s\",\"len\":%u,\"text\":\"%s\"}",
             i == since ? "" : ",", (unsigned long)r.seq, (unsigned long)r.t_ms, kChName[r.ch],
             fx::kind_name(r.kind), r.len, r.text);
    s += buf;
  }
  xSemaphoreGive(gLock);
  s += "]}";
  http.send(200, "application/json", s);
}

static void handleDevices() {
  String s;
  s.reserve(4096);
  s = "{\"now_ms\":";
  s += millis();
  s += ",\"reads\":[";
  bool first = true;
  xSemaphoreTake(gLock, portMAX_DELAY);
  for (uint8_t i = 0; i < fx::kCacheSlots; i++) {
    const fx::CacheEntry &e = pairer.entry(i);
    if (!e.used) continue;
    uint32_t idx = 0;
    const fx::Area *a = fx::area_for(e.addr, idx);
    char name[16] = "?";  // first point/word; X/Y use FX octal numbering
    if (a) snprintf(name, sizeof name, a->octal ? "%s%lo" : "%s%lu", a->name, (unsigned long)idx);
    char head[160];
    snprintf(head, sizeof head, "%s{\"addr\":\"%04lX\",\"count\":%u,\"area\":\"%s\",\"first\":\"%s\",\"age_ms\":%lu,\"hits\":%lu,\"hex\":\"",
             first ? "" : ",", (unsigned long)e.addr, e.count, a ? a->name : "?", name,
             (unsigned long)(millis() - e.t_ms), (unsigned long)e.hits);
    s += head;
    for (uint16_t b = 0; b < e.count; b++) {
      char h[3];
      snprintf(h, sizeof h, "%02X", e.data[b]);
      s += h;
    }
    s += "\"";
    if (a && !a->bits && e.count % 2 == 0) {  // 16-bit little-endian words (D, TN, CN)
      s += ",\"words\":[";
      for (uint16_t w = 0; w < e.count / 2; w++) {
        if (w) s += ",";
        s += (int)(int16_t)(e.data[2 * w] | (e.data[2 * w + 1] << 8));
      }
      s += "]";
    }
    s += "}";
    first = false;
  }
  xSemaphoreGive(gLock);
  s += "]}";
  http.send(200, "application/json", s);
}

static const char kIndex[] PROGMEM = R"HTML(<!doctype html><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>FX3U sniffer</title>
<style>body{font:14px system-ui,sans-serif;margin:16px;max-width:900px}pre{background:#f4f4f4;padding:8px;overflow:auto}
@media(prefers-color-scheme:dark){body{background:#111;color:#ddd}pre{background:#222}}</style>
<h1>FX3U sniffer (RX-only)</h1><p>Read-only. Nothing is sent to the PLC.
<a href=/api/status>status</a> · <a href=/api/devices>devices</a> · <a href=/api/frames>frames</a></p>
<h2>Status</h2><pre id=s></pre><h2>Devices</h2><pre id=d></pre>
<script>async function r(){try{s.textContent=JSON.stringify(await(await fetch('/api/status')).json(),null,1);
d.textContent=JSON.stringify(await(await fetch('/api/devices')).json(),null,1)}catch(e){}}r();setInterval(r,2000)</script>
)HTML";

static void handleIndex() { http.send_P(200, "text/html", kIndex); }

// ------------------------------------------------------------------ setup / loop
void setup() {
  Serial.begin(115200);  // USB CDC (service console), not connected to the PLC
  delay(300);
  Serial.printf("[boot] build=%s rx_plc_tx=GPIO%d rx_plc_rx=GPIO%d tx=NONE tcp=%d\n", FX_BUILD_ID,
                digitalPinToGPIONumber(FX_PIN_PLC_TX), digitalPinToGPIONumber(FX_PIN_PLC_RX), FX_ENABLE_TCP);
  gLock = xSemaphoreCreateMutex();
#if FX_FIXED_BAUD
  for (uint8_t i = 0; i < fx::kBaudCount; i++)
    if (fx::kBauds[i] == FX_FIXED_BAUD) hunter.set_index(i);
#endif
  openUarts(hunter.baud());
  verifyNoOutputs();  // halts here if any tap/D6 pin can drive

  xTaskCreate(readerTask, "fx_reader", 6144, nullptr, 3, nullptr);  // above loopTask (prio 1)

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(FX_HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.setTxPower(FX_WIFI_TX_POWER);
  WiFi.setAutoReconnect(true);
  if (MDNS.begin(FX_HOSTNAME)) MDNS.addService("http", "tcp", 80);

  http.on("/", handleIndex);
  http.on("/api/status", handleStatus);
  http.on("/api/frames", handleFrames);
  http.on("/api/devices", handleDevices);
  http.onNotFound([] { http.send(404, "text/plain", "read-only sniffer: GET /api/{status,frames,devices}"); });
  http.begin();
#if FX_ENABLE_TCP
  tcp.begin();
  tcp.setNoDelay(true);
#endif
}

void loop() {
  http.handleClient();

#if FX_ENABLE_TCP
  if (tcp.hasClient()) {  // single client; the newest connection wins
    WiFiClient c = tcp.accept();
    xSemaphoreTake(gLock, portMAX_DELAY);
    if (tcpClient) tcpClient.stop();
    tcpClient = c;
    xSemaphoreGive(gLock);
    c.printf("# fx3u-sniffer %s rx-only; input is ignored\n", FX_BUILD_ID);
  }
  if (tcpClient) {
    while (tcpClient.available()) tcpClient.read();  // discard: never forwarded anywhere
  }
#endif

  static uint32_t lastLog = 0;
  if (millis() - lastLog > 10000) {
    lastLog = millis();
    xSemaphoreTake(gLock, portMAX_DELAY);
    uint32_t b = hunter.baud(), f0 = st[0].frames_ok, f1 = st[1].frames_ok, b0 = st[0].bad, b1 = st[1].bad;
    xSemaphoreGive(gLock);
    Serial.printf("[stat] wifi=%d ip=%s baud=%lu tx_frames=%lu rx_frames=%lu bad=%lu/%lu\n", WiFi.status(),
                  WiFi.localIP().toString().c_str(), (unsigned long)b, (unsigned long)f0, (unsigned long)f1,
                  (unsigned long)b0, (unsigned long)b1);
  }
  delay(2);
}
