// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Device firmware (development stage). Draws the same radar as the simulator, from demo traffic or a live feed.
//
// Staying recoverable matters more than anything else here: the case is sealed and Wi-Fi is the only way in.
//  - The bootloader has rollback on. This image never confirms itself at boot. Until it is confirmed, any reset returns
//    to the firmware in the other slot, and it re-points the boot selector there at start-up to make sure.
//  - Unconfirmed and left alone for 30 minutes, it restarts (back to the other slot).
//  - /ota writes only the other slot. Before erasing it, this image confirms itself: by then it has joined Wi-Fi and is
//    receiving the upload, and a half-written slot must never be the only thing left. /ota/dry receives without writing.
//  - Wi-Fi: it joins the strongest of the networks the device already knows. If it cannot join any, it puts up its own
//    setup hotspot (and keeps retrying the known networks). Requests arriving over that open hotspot can only reach the
//    Wi-Fi setup page, never the settings or the updater.
//  - The map and the fast drawing path live in the external memory (PSRAM). If that is ever missing the radar still runs,
//    more slowly and without a map.
#include <Arduino.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <PNGdec.h>
#include <miniz.h>
#include "quicktile.h"
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <driver/gpio_filter.h>
#include <driver/spi_master.h>
#include <hal/spi_ll.h>
#include <soc/gpio_struct.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_psram.h>
#include <esp_log.h>
#include <esp_task_wdt.h>
#include <esp_mac.h>
#include <esp_wifi.h>
#include <mbedtls/platform.h>
#include <mbedtls/sha256.h>
#include <atomic>

#include "admin_html.h"
#include "alert.h"
#include "bench.h"
#include "config.h"
#include "control.h"
#include "feed.h"
#include "flash_mode.h"
#include "networks.h"
#include "panel_init.h"
#include "pages.h"
#include "radar.h"
#include "refresh_clock.h"
#include "wifi_html.h"
#if __has_include("secrets.h")
#include "secrets.h"                                 // optional: Wi-Fi details for a development build
#endif

#define FW_VERSION "0.5.0-dev"
// Map and data servers ask programs to say who they are and where to find them.
#define USER_AGENT "RadarMASH/" FW_VERSION " (+https://github.com/jamielovelock/RadarMASH)"

extern "C" bool verifyRollbackLater() { return true; }   // stop the Arduino core confirming the image for us

using namespace rm;

// ---- board ----
static const int PIN_MOSI = 11, PIN_SCLK = 12, PIN_DC = 13, PIN_RST = 8, PIN_BL = 5, PIN_BTN = 38, PIN_BUZZ = 9;
static const uint32_t SPI_HZ = 80000000;
static const int BAND_ROWS = 40;

static WebServer server(80);
static Radar radar;
static SemaphoreHandle_t radar_mu;                 // the feed task and the web handlers both touch the radar
struct Lock { Lock() { xSemaphoreTake(radar_mu, portMAX_DELAY); } ~Lock() { xSemaphoreGive(radar_mu); } };

static const esp_partition_t *running_p = nullptr, *other_p = nullptr;
static esp_err_t arm_err = -1;
static uint32_t last_activity_ms = 0;
static void touch();                                // marks deliberate use of the device (defined with the web handlers)
static uint32_t frame_ms = 0, frames = 0;
static int brightness = 1023;
static char boot_note[40] = "", note2[34] = "", note3[34] = "";   // up to three lines of message over the radar
static bool live_mode = false;
static Watch watch;                                 // the worldwide emergency watch (see alert.h); guarded by the radar lock
static bool clock_auto = true, zone_known = false;  // the clock: time zone from the position, and whether it has been found yet
static int clock_offset_min = 0, zone_min = 0;
static PageData pages;                              // what the weather, board and log pages draw from; guarded by the radar lock
static Visitors visitors;                           // notices for unusual aircraft; guarded by the radar lock
static Button button;
static char api_key_now[25] = "";                   // the control key in force (a copy of the setting; empty for none)
static char visitor_types[96] = "";
static uint16_t page_cycle_s = 0;

// True only if the external memory chip really answered and is usable as heap (the Arduino flag alone is not proof).
static bool psramOk() { return esp_psram_is_initialized() && heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0; }

// A secure connection needs about 40 KB for as long as it is open, most of it two 16 KB buffers, and this platform gives
// it internal memory only. There is little of that, and megabytes of external memory. So the large pieces go outside
// (inside only if that is full), and the small ones, which the sums at the start of a connection use hard, stay inside
// (outside only if that is full).
// The lookups' connection goes outside altogether, as does anything that would leave less than TLS_LEAVE inside: two
// connections being started at once would otherwise use up what the network itself needs.
static TaskHandle_t feed_task = nullptr, lookup_task = nullptr;
static bool looking() { return lookup_task && xTaskGetCurrentTaskHandle() == lookup_task; }
static const size_t TLS_LEAVE = 24 * 1024;
static void *tlsCalloc(size_t n, size_t size) {
  const uint32_t in = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, out = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  const bool outside = (size && n >= 2048 / size) || looking() || heap_caps_get_free_size(in) < TLS_LEAVE;
  return outside ? heap_caps_calloc_prefer(n, size, 2, out, in) : heap_caps_calloc_prefer(n, size, 2, in, out);
}

// ---- panel ----
// Drawing and sending run side by side on the two processor cores: the main loop draws a strip into one of two buffers
// and hands it over; the sender task works out what changed, turns it for the panel and clocks it out over SPI while the
// loop is already drawing the next strip.
// Word-aligned: the checksum reads the strips a word at a time, and the SPI driver's DMA wants an aligned buffer.
static const int STRIPS = 3;                              // one being sent, two being drawn. A fourth: 5% faster with 8 planes, for 14 KB of scarce memory
static uint16_t strips[STRIPS][SCREEN_W * BAND_ROWS] __attribute__((aligned(4)));   // upright strips of the picture
static const int PIECE = 60;                              // columns turned and sent at a time
static const int HALF = PIECE / 2;                        // with overlap: one half on the wire while the other is turned
static uint16_t turned[PIECE * BAND_ROWS] __attribute__((aligned(4)));         // a piece of a block as the panel wants it (sender task only)
static bool raw_window = true, overlap = true;            // /bench?win=0&overlap=0 turn them off, to compare
struct StripJob { uint8_t buf; int16_t y0; bool last; uint32_t drawn; };   // drawn: a bit for each cell that was
static const uint8_t NO_STRIP = 0xFF;                     // a job that only ends the frame
static QueueHandle_t free_q, work_q;
static volatile uint32_t frames_out = 0, frames_sent = 0;  // handed to the sender, and finished by it: equal when it is idle
static volatile uint32_t picture = 0;                     // running checksum of every frame sent, for the speed test

// The panel is driven through the ESP-IDF SPI driver with DMA, which clocks a whole block out at the full 80 MHz. (The
// Arduino SPI class feeds the hardware 64 bytes at a time and manages a little over half that.)
static spi_device_handle_t panel = nullptr;
static esp_err_t panel_err = ESP_OK;

static void spiOut(const uint8_t *data, size_t n) {
  if (!panel || !n) return;
  spi_transaction_t t = {};
  t.length = n * 8;
  if (n <= 4) { t.flags = SPI_TRANS_USE_TXDATA; memcpy(t.tx_data, data, n); }
  else t.tx_buffer = data;                                  // must be DMA-capable memory: the static buffers are
  esp_err_t e = spi_device_polling_transmit(panel, &t);
  if (e != ESP_OK) panel_err = e;
}

static void panelCmd(uint8_t cmd, const uint8_t *data, size_t n) {
  digitalWrite(PIN_DC, LOW); spiOut(&cmd, 1);
  digitalWrite(PIN_DC, HIGH);
  if (n) spiOut(data, n);
}

static void panelSettings() {                            // the panel's start-up commands, as the original firmware sends them
  const uint8_t *p = PANEL_INIT;
  for (uint16_t i = 0; i < PANEL_INIT_COUNT; i++) {
    panelCmd(p[0], p + 3, p[2]);
    if (p[1]) delay(p[1]);
    p += 3 + p[2];
  }
}
// After power is put on (cold), the panel is held in reset for a while first, for its supply to settle, and given longer
// after it. A restart leaves it powered and settled, so then the short reset is enough.
static void panelInit(bool cold = false) {
  pinMode(PIN_DC, OUTPUT); digitalWrite(PIN_DC, HIGH);
  pinMode(PIN_RST, OUTPUT);
  if (cold) { digitalWrite(PIN_RST, LOW); delay(50); }
  digitalWrite(PIN_RST, HIGH); delay(cold ? 50 : 5);
  digitalWrite(PIN_RST, LOW); delay(10); digitalWrite(PIN_RST, HIGH); delay(120);
  if (!panel) {
    spi_bus_config_t bus = {};
    bus.mosi_io_num = PIN_MOSI; bus.miso_io_num = -1; bus.sclk_io_num = PIN_SCLK; bus.quadwp_io_num = -1; bus.quadhd_io_num = -1;
    bus.max_transfer_sz = SCREEN_W * BAND_ROWS * 2;
    panel_err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    spi_device_interface_config_t dev = {};
    dev.clock_speed_hz = SPI_HZ; dev.mode = 0; dev.spics_io_num = -1; dev.queue_size = 1; dev.flags = SPI_DEVICE_NO_DUMMY;
    if (panel_err == ESP_OK) panel_err = spi_bus_add_device(SPI2_HOST, &dev, &panel);
    if (panel_err == ESP_OK) panel_err = spi_device_acquire_bus(panel, portMAX_DELAY);   // the only device: keep the bus
  }
  panelSettings();
}

// The window commands straight on the registers: through the driver each of the six took ~22 us. Only when nothing is
// on the wire; the driver sets these registers again on its next transfer, and they are put back here too.
HOT static void rawOut(spi_dev_t *hw, uint32_t word, int bits) {
  hw->data_buf[0] = word;
  hw->ms_dlen.ms_data_bitlen = bits - 1;
  spi_ll_apply_config(hw);
  hw->cmd.usr = 1;
  while (hw->cmd.usr) {}
}
HOT static void rawCmd(spi_dev_t *hw, uint8_t c, uint32_t data, int bits) {
  GPIO.out_w1tc = 1u << PIN_DC; rawOut(hw, c, 8);
  GPIO.out_w1ts = 1u << PIN_DC;
  if (bits) rawOut(hw, data, bits);
}
HOT static void window(const uint8_t *cols, const uint8_t *rows) {
  if (!raw_window) { panelCmd(0x2A, cols, 4); panelCmd(0x2B, rows, 4); panelCmd(0x2C, nullptr, 0); return; }
  spi_dev_t *const hw = &GPSPI2;
  const uint32_t dma = hw->dma_conf.val, dlen = hw->ms_dlen.val;
  hw->dma_conf.dma_tx_ena = 0;                             // from data_buf, not DMA
  uint32_t c, r; memcpy(&c, cols, 4); memcpy(&r, rows, 4);   // the first byte goes out first
  rawCmd(hw, 0x2A, c, 32); rawCmd(hw, 0x2B, r, 32); rawCmd(hw, 0x2C, 0, 0);
  hw->dma_conf.val = dma; hw->ms_dlen.val = dlen;
  spi_ll_apply_config(hw);
}

// With overlap, half a piece is turned while the other half is on the wire, across blocks too.
static spi_transaction_t wire;
static bool flying = false;
static int side = 0;
// irq: sleep while a piece is on the wire instead of watching it, so the drawing helper on this core can use that time.
static bool irq_send = true;                               // /bench?irq=0 to compare
HOT static void land() {
  if (!flying) return;
  spi_transaction_t *r;
  if (irq_send) spi_device_get_trans_result(panel, &r, portMAX_DELAY);
  else spi_device_polling_end(panel, portMAX_DELAY);
  flying = false;
}

// The panel is mounted a quarter turn round: upright (x, y) is panel column 359 - y, panel row x. So an upright block of
// rows and columns becomes a block of panel columns and rows, sent row by row, most-significant byte first.
HOT static void pushBlock(const uint16_t *band, int y0, int x0, int x1) {   // columns x0..x1 of the strip starting at row y0
  int c0 = SCREEN_H - BAND_ROWS - y0, c1 = SCREEN_H - 1 - y0;
  uint8_t cols[4] = {(uint8_t)(c0 >> 8), (uint8_t)c0, (uint8_t)(c1 >> 8), (uint8_t)c1};
  uint8_t rows[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  const int per = overlap ? HALF : PIECE;
  for (int x = x0; x <= x1; side ^= overlap) {               // the panel carries on where the last piece ended
    const bool first = x == x0;
    uint16_t *out = turned + (overlap ? side * HALF * BAND_ROWS : 0);
    int n = 0;
    for (const int end = min(x + per, x1 + 1); x < end; x++)
      for (int y = BAND_ROWS - 1; y >= 0; y--) out[n++] = __builtin_bswap16(band[y * SCREEN_W + x]);
    land();
    if (first) window(cols, rows);
    if (!overlap) { spiOut((const uint8_t *)out, (size_t)n * 2); continue; }
    wire = {};
    wire.length = (size_t)n * 16;
    wire.tx_buffer = out;
    const esp_err_t e = irq_send ? spi_device_queue_trans(panel, &wire, portMAX_DELAY) : spi_device_polling_start(panel, &wire, portMAX_DELAY);
    flying = e == ESP_OK;
    if (!flying) panel_err = e;
  }
}

// Only the parts of the screen that changed are sent: most of it is the same from one frame to the next, and sending
// all 259 KB every time is what would limit the frame rate. Each strip is divided into slices a few columns wide and a
// checksum of what each one last showed is remembered; a slice is sent when its checksum changes (see changedSpans).
// (Comparing against a full copy of the last frame also works, but reading that copy back from PSRAM cost more than the
// sending it saved.)
// The drawing works the same way one step earlier (see CellPlan): cells whose shapes have not changed are not even drawn,
// and are passed over here. Those that were drawn are still compared, as a shape can move without changing a pixel.
static_assert(CELL_H == BAND_ROWS, "a cell is one strip tall");
static uint32_t slice_sum[SCREEN_H / BAND_ROWS][SLICES_X];
static bool send_all = true;
static CellPlan plan;                                     // the main loop's; the sender is told what it needs in each job
static uint32_t perf_plan_us = 0, perf_drawn_cells = 0;
static uint32_t perf_draw_us = 0, perf_wait_us = 0, perf_diff_us = 0, perf_send_us = 0, perf_sent_px = 0, perf_blocks = 0, perf_frames = 0;

HOT static void pushBand(const uint16_t *band, int y0, uint32_t drawn) {
  uint32_t t = micros();
  Span spans[CELLS_X * 2];
  const int n = changedSpans(band, drawn, slice_sum[y0 / BAND_ROWS], send_all, spans);
  perf_diff_us += micros() - t;
  t = micros();
  for (int i = 0; i < n; i++) {
    pushBlock(band, y0, spans[i].x0, spans[i].x1);
    perf_sent_px += (spans[i].x1 - spans[i].x0 + 1) * BAND_ROWS;
  }
  perf_blocks += n;
  perf_send_us += micros() - t;
}

// /panel asks the sender to start the panel again between frames, while it has the wire to itself: 1 sends the start-up
// commands only, 2 resets the panel first. For finding out what a panel showing only stripes after power-on (#9) lacks.
static volatile int panel_redo = 0;
static volatile uint32_t panel_redone = 0;
HOT static void senderTask(void *) {
  StripJob job;
  for (;;) {
    xQueueReceive(work_q, &job, portMAX_DELAY);
    if (job.buf != NO_STRIP) pushBand(strips[job.buf], job.y0, job.drawn);
    if (job.last || !uxQueueMessagesWaiting(work_q)) land();   // nothing left in flight when the sender may wait
    if (job.buf != NO_STRIP) xQueueSend(free_q, &job.buf, portMAX_DELAY);
    if (job.last) {
      for (auto &row : slice_sum) for (uint32_t v : row) picture = (picture ^ v) * 16777619u;
      frames_sent = frames_sent + 1;
      send_all = false;                                    // the whole screen has now been sent at least once
      if (panel_redo) {
        if (panel_redo == 2) panelInit(); else panelSettings();
        send_all = true;                                   // what the panel holds is anyone's guess: send it all again
        panel_redo = 0; panel_redone = panel_redone + 1;
      }
      // The loop feeds this task as fast as it can take it, so without a pause it might never stop running, the idle
      // task on this core would starve, and the watchdog would reset the device. Give way briefly, ten times a second:
      // doing so every frame cost several frames a second.
      static uint32_t paused = 0;
      if (millis() - paused >= 100) { vTaskDelay(pdMS_TO_TICKS(2)); paused = millis(); }
    }
  }
}

static void setBacklight(int v) {                  // 0..1023. The pin is active low.
  brightness = constrain(v, 0, 1023);
  ledcWrite(PIN_BL, 1023 - brightness);
}

// Draw the radar as it now stands and hand it to the sender, strip by strip. The caller holds the radar lock.
static void paint(Canvas &c) {
  radar.draw(c);
  if (!boot_note[0]) return;
  int lines = 1 + (note2[0] ? 1 : 0) + (note3[0] ? 1 : 0), top = 300 - (lines - 1) * 22;
  c.blendRect(0, top - 8, SCREEN_W, lines * 22 + 12, rgb(0, 14, 8), 225);
  c.textCentred(180, top, boot_note, 2, rgb(255, 240, 80));
  if (note2[0]) c.textCentred(180, top + 22, note2, 2, rgb(230, 230, 230));
  if (note3[0]) c.textCentred(180, top + 44, note3, 2, rgb(230, 230, 230));
}

static bool still = false;                                 // nothing on the screen changed in the last frame

// Both cores draw. The strips a frame needs are taken one at a time by whichever is free: the main loop, or a helper on
// the sender's core, which sends for only part of each frame. The helper gives way to the sender (a higher priority).
static bool two_cores = true;                              // /bench?cores=1 to compare
static TaskHandle_t helper = nullptr;
static uint8_t strip_list[SCREEN_H / BAND_ROWS];
static std::atomic<uint32_t> work{0};                      // the frame's strips: how many << 8 | the next to take
static std::atomic<int> helping{0};
static uint32_t perf_help_us = 0, perf_help_strips = 0;

static int claimStrip() {
  uint32_t v = work.load();
  do { if ((v & 0xFF) >= (v >> 8 & 0xFF)) return -1; } while (!work.compare_exchange_weak(v, v + 1));
  return strip_list[v & 0xFF];
}

HOT static void drawStrip(int i, bool help) {
  const int y0 = i * BAND_ROWS;
  const uint32_t drawn = plan.dirty[i];
  uint8_t buf;
  const uint32_t w = micros();
  xQueueReceive(free_q, &buf, portMAX_DELAY);            // waits here only if the sender is behind
  const uint32_t t = micros();
  Canvas c(strips[buf], y0, BAND_ROWS);
  c.plan = &plan;
  paint(c);
  const uint32_t d = micros() - t;
  if (help) { perf_help_us += d; perf_help_strips++; }
  else { perf_wait_us += t - w; perf_draw_us += d; }
  __atomic_fetch_add(&perf_drawn_cells, (uint32_t)__builtin_popcount(drawn), __ATOMIC_RELAXED);
  StripJob job{buf, (int16_t)y0, false, drawn};
  xQueueSend(work_q, &job, portMAX_DELAY);
}

HOT static void helperTask(void *) {
  uint32_t paused = 0;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    helping++;                                             // before taking a strip: the loop waits for this to drop
    for (int i; (i = claimStrip()) >= 0;) drawStrip(i, true);
    helping--;
    if (millis() - paused >= 100) { vTaskDelay(pdMS_TO_TICKS(1)); paused = millis(); }   // let this core's idle task run
  }
}

// The panel shows its picture from left to right, and a strip sent after it has passed still shows the sweep where it was:
// the line and the glow behind it look broken. So on the left half of its turn the strip where the
// sweep reaches furthest to the left goes out first. (On the right there is time enough, and from the top down is quicker.)
static const int GLOW_DEG = 30;                            // how much of the glow counts: the rest changes too little to see
static uint32_t stripOrder() {
  static const int N = SCREEN_H / BAND_ROWS;
  int16_t reach[N];
  std::fill(reach, reach + N, (int16_t)SCREEN_W);
  if (radar.set.sweep && radar.sweep_deg > 180)
    for (int d = 0; d <= GLOW_DEG; d += 10) {
      const float a = (radar.sweep_deg - d) * PI / 180.0f, sx = sinf(a), sy = -cosf(a);
      for (int r = 0; r <= (int)RADAR_RADIUS; r += 12) { int16_t &to = reach[(int)(CENTRE + sy * r) / BAND_ROWS]; to = min(to, (int16_t)(CENTRE + sx * r)); }
    }
  uint32_t n = 0;
  for (int i = 0; i < N; i++) if (plan.dirty[i]) strip_list[n++] = (uint8_t)i;
  std::stable_sort(strip_list, strip_list + n, [&](uint8_t p, uint8_t q) { return reach[p] < reach[q]; });
  return n;
}

static void renderFrame() {
  still = true;
  radar.prepare();
  uint32_t p = micros();
  plan.begin();
  Canvas notes(plan);
  paint(notes);
  plan.finish();
  perf_plan_us += micros() - p;
  frames_out = frames_out + 1;
  const uint32_t n = stripOrder();
  if (n) still = false;
  work.store(n << 8);
  // An empty sky is quicker on one core, and the first positions come sooner with the other core left to fetch them.
  if (two_cores && helper && n > 1 && radar.count) xTaskNotifyGive(helper);
  for (int i; (i = claimStrip()) >= 0;) drawStrip(i, false);
  while (helping.load()) {}                                // the helper finishes the strip it took
  StripJob end{NO_STRIP, 0, true, 0};
  xQueueSend(work_q, &end, portMAX_DELAY);
  frames++; perf_frames++;
}

// ---- the panel's refreshes ----
// The panel tells when it starts to show a picture, on a pin of its own: 58 or 59 times a second, each unit a little
// different. Frames keep to that and the sweep moves by whole refreshes, so its steps are all alike. Without the signal
// the pace is kept by the clock.
static const int PIN_TE = 15;
static RefreshClock beat;
static portMUX_TYPE beat_mu = portMUX_INITIALIZER_UNLOCKED;
static void IRAM_ATTR onRefresh() {
  const uint32_t now = micros();
  for (int i = 0, low = 0; i < 40; i++) {                  // other wires set the pin off too, for less than the 0.2 ms it lasts
    if (!(GPIO.in >> PIN_TE & 1) && ++low > 8) return;
    delayMicroseconds(1);
  }
  portENTER_CRITICAL_ISR(&beat_mu); beat.edge(now); portEXIT_CRITICAL_ISR(&beat_mu);
}
static void beatBegin() {
  pinMode(PIN_TE, INPUT);
  gpio_pin_glitch_filter_config_t calm = {};
  calm.clk_src = GLITCH_FILTER_CLK_SRC_DEFAULT; calm.gpio_num = (gpio_num_t)PIN_TE;
  gpio_glitch_filter_handle_t filter;
  if (gpio_new_pin_glitch_filter(&calm, &filter) == ESP_OK) gpio_glitch_filter_enable(filter);
  attachInterrupt(PIN_TE, onRefresh, RISING);
}
struct Beat { uint32_t count, since, period; bool on; };   // refreshes so far, and microseconds into this one
static Beat beatNow() {
  portENTER_CRITICAL(&beat_mu);
  const uint32_t now = micros();
  beat.run(now);                                           // runs on by itself where there is no signal
  const int32_t since = (int32_t)(now - beat.base);
  const Beat b{beat.count, since > 0 ? (uint32_t)since : 0, beat.period, beat.good(now)};
  portEXIT_CRITICAL(&beat_mu);
  return b;
}

static const uint32_t PACE_SLACK = 80;                     // how late a frame may start and still count as on time, percent of a refresh
static uint32_t pace_steps[4] = {}, pace_busy = 0, pace_worst = 0, pace_n = 0;   // frames by refreshes moved on (3: more); time a frame takes

// How long before a refresh a frame starts, us: the sweep is then sent before the panel comes to it, but not so early that
// the panel is still showing that part of the picture before. It comes to the left side first.
static const int HEAD_START = 9000, HEAD_SWING = 3000;
static int32_t headStart() { return HEAD_START - (radar.set.sweep ? (int32_t)(HEAD_SWING * sinf(radar.sweep_deg * PI / 180.0f)) : 0); }

// Waits until the next frame is due, and returns how many microseconds from now it will be seen. A frame that runs over is made up for by
// starting the next one straight away: only when that is not enough is a refresh missed out.
static uint32_t nextFrame() {
  static uint32_t target = 0, left_at = 0;
  const uint32_t busy = micros() - left_at;
  if (left_at) { pace_busy += busy; pace_worst = max(pace_worst, busy); pace_n++; }
  Beat b = beatNow();
  uint32_t next = target + 1;
  const int32_t wait = (int32_t)(next - 1 - b.count);
  if (wait > 3 || wait < -3) next = b.count + 1;           // a long stop, or the first frame
  else if (wait > 0) {
    const int32_t head = headStart();
    for (;;) {
      b = beatNow();
      const int32_t left = (int32_t)(next - 1 - b.count) * (int32_t)b.period - (int32_t)b.since - head;
      if (left <= 0) break;
      if (left > 2500) vTaskDelay(pdMS_TO_TICKS((left - 1500) / 1000));
    }
  } else while ((int32_t)(b.count + 1 - next) * (int32_t)b.period + (int32_t)b.since > (int32_t)(b.period * PACE_SLACK / 100)) next++;
  pace_steps[min<uint32_t>(next - target, 3)]++;
  target = next;
  left_at = micros();
  b = beatNow();
  const int32_t ahead = (int32_t)(next - b.count) * (int32_t)b.period - (int32_t)b.since;
  return ahead > 0 ? (uint32_t)ahead : 0;
}

static void drawFrame(bool demo) {
  static uint32_t last_start = 0;
  const uint32_t ahead_us = nextFrame();
  const uint64_t now_us = (uint64_t)esp_timer_get_time();
  const uint32_t t0 = (uint32_t)(now_us / 1000);
  frame_ms = t0 - last_start; last_start = t0;             // time from one frame to the next, sending included
  Lock lock;
  if (demo) {
    demoTraffic(radar, t0);
    static uint32_t noted = 0;
    if (t0 - noted > 2000) { noted = t0; pages.seen.note(radar, (long long)time(nullptr), t0); }
  }
  watch.tick(radar, t0, radar.set.alerts && live_mode);
  visitors.tick(radar, t0, radar.set.visitors);
  pageTick(radar, watch, page_cycle_s, t0);
  pages.utc_offset_min = clock_auto ? (zone_known ? zone_min : 0) : clock_offset_min;
  radar.clock_min = (int16_t)clockMinutes((long long)time(nullptr), clock_auto ? (zone_known ? zone_min : 0) : clock_offset_min);
  radar.clock_utc = clock_auto && !zone_known;       // zone not found yet: UTC, marked Z
  radar.tick(t0, ahead_us + (uint32_t)(now_us % 1000));
  renderFrame();
}

// ---- which firmware boots ----
static int runningState() { esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED; esp_ota_get_state_partition(running_p, &st); return (int)st; }
static bool confirmed() {
  const esp_partition_t *b = esp_ota_get_boot_partition();
  return b && b->address == running_p->address && runningState() == ESP_OTA_IMG_VALID;
}
static bool confirmSelf() {
  if (esp_ota_set_boot_partition(running_p) != ESP_OK) return false;
  esp_ota_mark_app_valid_cancel_rollback();
  return confirmed();
}
static bool otherHasApp() { esp_app_desc_t d; return other_p && esp_ota_get_partition_description(other_p, &d) == ESP_OK; }
static void goHome() {
  if (otherHasApp()) esp_ota_set_boot_partition(other_p);
  delay(200); ESP.restart();
}

// ---- live data (its own task, so a slow reply never freezes the sweep) ----
static int refresh_s = 5;
static int feed_count = -1, feed_errors = 0, feed_failing = 0, lookups = 0;
static uint32_t feed_ok_ms = 0;
static String feed_url = FEED_ADSB_FI;              // swapped between the two built-in feeds when one stops answering
static bool include_ground = false;
static Aircraft *fresh = nullptr;                   // the feed task's working list (in PSRAM when there is some)

struct RouteEntry { char callsign[9]; RouteInfo info; bool known; uint32_t when_ms; };
static const int ROUTES_KEPT = 96;                  // more than MAX_AIRCRAFT, or a full sky would be looked up over and over
static RouteEntry *route_cache = nullptr;           // in PSRAM when there is some; written with the lock held
static int route_next = 0;
static RouteEntry *findRoute(const char *cs) {
  for (int i = 0; i < ROUTES_KEPT; i++) if (route_cache[i].callsign[0] && strcmp(route_cache[i].callsign, cs) == 0) return &route_cache[i];
  return nullptr;
}

// Secure connections are checked against the built-in list of certificate authorities (the same list browsers trust),
// so a feed or map server is who it says it is. Plain http:// addresses, for a server on the home network, are allowed.
static bool verify_certs = true;
static WiFiClient plain_client[2];                  // one a task, as with the secure ones below
static void secure(WiFiClientSecure &c) { if (verify_certs) c.useBuiltinCACertBundle(); else c.setInsecure(); }

// Starting a secure connection is a lot of work, and the feed is asked every few seconds, so the last connection is kept
// and used again if the next request is to the same site. The feed task and the lookup task have one each, so that asking
// about a route neither closes the feed's nor holds up the positions. Each task closes its own before it opens another.
// Anything else that needs the memory sets link_wanted and waits for linksOpen() to clear.
struct Link { WiFiClientSecure tls; HTTPClient http; String site; bool verify; };
static Link *links[2] = {};                         // the feed task's, the lookup task's
static volatile bool link_open[2] = {}, link_wanted = false;
static int myLink() { return looking(); }
static bool linksOpen() { return link_open[0] || link_open[1]; }
static int links_opened = 0, links_reused = 0;
// The last request that failed: its HTTP code (429 is the site saying "too many requests"; below 1, no answer; -200, an
// empty answer) and when. Shown in /api/status, because "the feed had an error" does not say whose fault it was.
static int fail_code = 0; static uint32_t fail_ms = 0;
static int last_code[2] = {};                       // and the code of the last request of each task

static void closeLink() {
  const int me = myLink();
  if (links[me]) { links[me]->tls.stop(); delete links[me]; links[me] = nullptr; }
  link_open[me] = false;
}

// Sends a request and returns the HTTP code, or less than 1 if there was no answer. The caller reads all of the reply and
// then calls doneLink(true), or doneLink(false) if it did not: what is left of one reply must not be taken for the next.
static int getLink(const String &url) {
  const int me = myLink();
  Link *&kept_link = links[me];
  int slash = url.indexOf('/', url.indexOf("://") + 3);
  String site = slash < 0 ? url : url.substring(0, slash);
  bool secured = url.startsWith("https://");
  for (;;) {
    bool again = kept_link && kept_link->site == site && kept_link->verify == verify_certs && kept_link->http.connected();
    if (!again) {
      closeLink();
      kept_link = new Link();
      link_open[me] = true;
      kept_link->site = site; kept_link->verify = verify_certs;
      secure(kept_link->tls);
      kept_link->http.setReuse(secured);
      links_opened++;
    } else links_reused++;
    HTTPClient &http = kept_link->http;
    http.setUserAgent(USER_AGENT);
    http.setConnectTimeout(8000); http.setTimeout(8000);
    int code = (secured ? http.begin(kept_link->tls, url) : http.begin(plain_client[me], url)) ? http.GET() : -100;
    if (code > 0 || !again) return code;
    closeLink();                                     // the site had closed the kept one: once more, with a new one
  }
}
static void doneLink(bool all_read) {
  Link *kept_link = links[myLink()];
  if (!kept_link) return;
  kept_link->http.end();
  if (!all_read || !kept_link->site.startsWith("https://") || !kept_link->http.connected()) closeLink();
}

static bool httpsGet(const String &url, String &body) {
  int code = last_code[myLink()] = getLink(url);
  bool ok = code == 200 || code == 404;             // 404 is the route service's "unknown callsign"
  const bool refused = code == 429 && links[myLink()]->http.getSize() >= 0 && links[myLink()]->http.getSize() < 2048;
  if (ok || refused) body = links[myLink()]->http.getString();    // (a refusal is read too: the connection is still good)
  if (!ok || !body.length()) { fail_code = code == 200 ? -200 : code; fail_ms = millis() | 1; }
  ok = ok && body.length() > 0;
  doneLink(ok || refused);
  return ok;
}

// A request to one of the aircraft services, which must not be asked too often: waits first if the last was only just now.
static bool aircraftGet(const String &url, String &body) {
  static uint32_t last_ms = 0;
  if (uint32_t wait = feedGapMs(millis(), last_ms)) vTaskDelay(pdMS_TO_TICKS(wait) + 1);
  bool ok = httpsGet(url, body);
  last_ms = millis() | 1;
  return ok;
}

static int feed_refusals = 0;                       // positions refused in a row, for asking too often
static int asked_nm = 0;                            // how far out the last request for positions reached
static void pollFeed() {
  double lat, lon; int nm, limit;
  { Lock lock; lat = radar.home_lat; lon = radar.home_lon; nm = feedRadiusNm(radar.feedRangeKm()); limit = constrain((int)radar.set.max_aircraft, 1, MAX_AIRCRAFT); }
  asked_nm = nm;
  String url, url_before;
  { Lock lock; url = url_before = feed_url; }
  url.replace("{lat}", String(lat, 4)); url.replace("{lon}", String(lon, 4)); url.replace("{nm}", String(nm));
  String body;
  int n = aircraftGet(url, body) ? parseAircraft(body.c_str(), body.length(), lat, lon, include_ground, fresh, limit) : -1;
  feed_refusals = last_code[0] == 429 ? feed_refusals + 1 : 0;
  body = String();
  Lock lock;
  if (radar.home_lat != lat || radar.home_lon != lon) return;   // the scope moved while this was being fetched: wrong sky
  if (n < 0) {
    feed_errors++;
    if (++feed_failing >= 2 && feed_url == url_before) {
      if (feed_url == FEED_ADSB_FI) { feed_url = FEED_ADSB_LOL; feed_failing = 0; }
      else if (feed_url == FEED_ADSB_LOL) { feed_url = FEED_ADSB_FI; feed_failing = 0; }
    }
    return;
  }
  for (int i = 0; i < n; i++) {
    RouteEntry *e = findRoute(fresh[i].callsign);
    if (!e || !e->known) continue;
    memcpy(fresh[i].airline, e->info.airline, sizeof fresh[i].airline);
    memcpy(fresh[i].origin, e->info.origin, sizeof fresh[i].origin);
    memcpy(fresh[i].dest, e->info.dest, sizeof fresh[i].dest);
  }
  radar.update(fresh, n, millis());
  if (!watch.away) {                                 // what has been seen from home, and anything unusual among it
    pages.seen.note(radar, (long long)time(nullptr), millis());
    if (radar.set.visitors) visitors.check(radar, visitor_types, radar.set.visitor_heli, millis());
  }
  feed_count = n; feed_ok_ms = millis(); feed_failing = 0;
}

struct AirportEntry { char icao[5], iata[5]; double lat, lon; };
static AirportEntry airport_cache[24];
static int airport_next = 0, second_opinions = 0, routes_rejected = 0;

static bool airportInfo(const char *icao, AirportEntry &out) {
  for (AirportEntry &e : airport_cache) if (e.icao[0] && strcmp(e.icao, icao) == 0) { out = e; return true; }
  String url = AIRPORT_HEXDB, body;
  url.replace("{icao}", icao);
  AirportEntry e = {};
  if (!httpsGet(url, body) || !parseHexdbAirport(body.c_str(), body.length(), e.iata, e.lat, e.lon)) return false;
  snprintf(e.icao, sizeof e.icao, "%s", icao);
  airport_cache[airport_next] = e; airport_next = (airport_next + 1) % (int)(sizeof airport_cache / sizeof airport_cache[0]);
  out = e;
  return true;
}

// The first service's answer is used if it fits where the aircraft is; if it has none, or one that does not fit, a second
// service is asked and its answer held to the same test. A route that fails is not shown: no route is better than a wrong
// one. Connecting to a service takes seconds and each question after that a fraction of one, so several callsigns are
// asked about at once. The second service waits for the next cycle, so that positions are never held up by both.
struct RouteAsk { char cs[9]; double lat, lon; float track; int climb; RouteInfo info; bool rejected; };
static const int ROUTES_AT_ONCE = 8;
static const uint32_t ROUTES_MS = 8000;             // ask no more after this long: the positions are getting old
static RouteAsk second_asks[ROUTES_AT_ONCE];
static int second_count = 0;

static void storeRoute(const RouteAsk &q) {
  Lock lock;
  RouteEntry *e = findRoute(q.cs);
  if (!e) { e = &route_cache[route_next]; route_next = (route_next + 1) % ROUTES_KEPT; }
  memcpy(e->callsign, q.cs, sizeof e->callsign); e->info = q.info; e->known = q.info.airline[0] || q.info.origin[0]; e->when_ms = millis();
  if (!e->known) return;
  for (int i = 0; i < radar.count; i++) {
    Aircraft &a = radar.ac[i];
    if (strcmp(a.callsign, q.cs) != 0) continue;
    memcpy(a.airline, q.info.airline, sizeof a.airline); memcpy(a.origin, q.info.origin, sizeof a.origin); memcpy(a.dest, q.info.dest, sizeof a.dest);
  }
}

static void askSecondService() {
  uint32_t began = millis();
  int done = 0;
  for (; done < second_count && millis() - began < ROUTES_MS; done++) {
    RouteAsk &q = second_asks[done];
    String url = ROUTE_HEXDB, body;
    url.replace("{callsign}", q.cs);
    char o[5], d[5];
    if (!httpsGet(url, body)) { second_count = 0; return; }                // network trouble: start again with these next cycle
    if (parseHexdbRoute(body.c_str(), body.length(), o, d)) {
      AirportEntry ao, ad;
      if (airportInfo(o, ao) && airportInfo(d, ad)) {
        RouteInfo second = q.info;
        snprintf(second.origin, sizeof second.origin, "%s", ao.iata); snprintf(second.dest, sizeof second.dest, "%s", ad.iata);
        second.o_lat = ao.lat; second.o_lon = ao.lon; second.d_lat = ad.lat; second.d_lon = ad.lon; second.have_pos = true;
        if (routeFit(second, q.lat, q.lon, q.track, q.climb) == RouteFit::Fits) q.info = second;
      }
    }
    { Lock lock; second_opinions++; routes_rejected += q.rejected; }
    storeRoute(q);
  }
  second_count -= done;
  for (int i = 0; i < second_count; i++) second_asks[i] = second_asks[done + i];
}

static void lookupRoutes() {
  if (second_count) { askSecondService(); return; }
  static RouteAsk asks[ROUTES_AT_ONCE];
  int n = 0;
  {
    Lock lock;
    for (int i = 0; i < radar.count && n < ROUTES_AT_ONCE; i++) {
      float x, y;
      const Aircraft &a = radar.ac[i];
      if (!lookupableCallsign(a.callsign) || !radar.project(a, x, y)) continue;
      RouteEntry *e = findRoute(a.callsign);
      if (e && (e->known || millis() - e->when_ms < 30UL * 60UL * 1000UL)) continue;
      RouteAsk &q = asks[n++];
      q = RouteAsk();
      memcpy(q.cs, a.callsign, sizeof q.cs); q.lat = a.lat; q.lon = a.lon; q.track = a.track_deg; q.climb = a.climb_fpm;
    }
  }
  uint32_t began = millis();
  for (int i = 0; i < n && millis() - began < ROUTES_MS; i++) {
    RouteAsk &q = asks[i];
    String url = ROUTE_ADSBDB, body;
    url.replace("{callsign}", q.cs);
    bool answered = httpsGet(url, body);
    RouteResult res = answered ? parseRoute(body.c_str(), body.length(), q.info) : RouteResult::Bad;
    { Lock lock; lookups++; }
    if (!answered) return;                                                 // network trouble: ask again next cycle
    if (res == RouteResult::Bad) continue;
    if (res == RouteResult::Found && routeFit(q.info, q.lat, q.lon, q.track, q.climb) != RouteFit::DoesNotFit) { storeRoute(q); continue; }
    q.rejected = res == RouteResult::Found;
    q.info.origin[0] = q.info.dest[0] = 0; q.info.have_pos = false;        // keep the airline name, drop the route
    second_asks[second_count++] = q;
  }
}

static bool fetchBytes(const String &url, uint8_t *&data, int &len);

// ---- the emergency watch and the time zone ----
static uint32_t watched_ms = 0, watch_test_until = 0, zone_ms = 0;
static int watch_polls = 0;
static Aircraft *watch_list = nullptr;
static const int WATCH_LIST = 8;

static void watchWorld() {
  bool want; double lat, lon;
  uint32_t now = millis();
  { Lock lock; want = radar.set.alerts && live_mode && !(watch_test_until && (int32_t)(now - watch_test_until) < 0);
    lat = watch.away ? watch.back_lat : radar.home_lat; lon = watch.away ? watch.back_lon : radar.home_lon; }
  if (!want || (watched_ms && now - watched_ms < (uint32_t)WATCH_EVERY_S * 1000UL)) return;
  watched_ms = now | 1;
  if (!watch_list) {
    watch_list = (Aircraft *)heap_caps_malloc(sizeof(Aircraft) * WATCH_LIST, psramOk() ? MALLOC_CAP_SPIRAM : MALLOC_CAP_DEFAULT);
    if (!watch_list) return;
    for (int i = 0; i < WATCH_LIST; i++) new (&watch_list[i]) Aircraft();
  }
  String body;
  int n = aircraftGet(WATCH_ADSB_FI, body) ? parseAircraft(body.c_str(), body.length(), lat, lon, false, watch_list, WATCH_LIST) : -1;
  if (n < 0) { body = String(); n = aircraftGet(WATCH_ADSB_LOL, body) ? parseAircraft(body.c_str(), body.length(), lat, lon, false, watch_list, WATCH_LIST) : -1; }
  body = String();
  if (n < 0) return;                                 // no answer is not the same as all clear
  for (int i = 1; i < n; i++)                        // the nearest to home is the one offered
    if (distanceKm(lat, lon, watch_list[i].lat, watch_list[i].lon) < distanceKm(lat, lon, watch_list[0].lat, watch_list[0].lon)) {
      Aircraft t = watch_list[0]; watch_list[0] = watch_list[i]; watch_list[i] = t;
    }
  Lock lock;
  watch_polls++;
  if (!(watch_test_until && (int32_t)(millis() - watch_test_until) < 0)) watch.found(watch_list, n);
}

// The weather where the radar is, and with it the time zone: asked for when the position changes and every quarter of
// an hour after that. One small request serves the clock, the weather page and dimming at sunset.
static bool zone_wanted = false;
static double zone_lat = 0, zone_lon = 0, zone_for_lat = 1e9, zone_for_lon = 1e9;
static int weather_fetches = 0;
static void lookupZone() {
  bool want; double lat, lon;
  { Lock lock; want = zone_wanted; lat = zone_lat; lon = zone_lon; if (!want) { zone_known = false; pages.wx = Weather(); } }
  bool moved = lat != zone_for_lat || lon != zone_for_lon;
  uint32_t now = millis();
  if (!want || (!moved && zone_ms && now - zone_ms < (uint32_t)WEATHER_EVERY_S * 1000UL)) return;
  zone_for_lat = lat; zone_for_lon = lon;
  String url = WEATHER_OPEN_METEO, body;
  url.replace("{lat}", String(lat, 2)); url.replace("{lon}", String(lon, 2));     // to about a kilometre: all the weather needs
  Weather fresh_wx;
  bool ok = httpsGet(url, body) && parseWeather(body.c_str(), body.length(), fresh_wx);
  body = String();
  Lock lock;
  if (ok) { pages.wx = fresh_wx; zone_known = true; zone_min = fresh_wx.utc_offset_min; zone_ms = now | 1; weather_fetches++; }
  else { if (moved) { zone_known = false; pages.wx = Weather(); } zone_ms = (now - (uint32_t)(WEATHER_EVERY_S - 300) * 1000UL) | 1; }   // try again in five minutes
}

// ---- keeping map tiles and logos across restarts ----
// The device has a small filesystem that the original firmware also uses. RadarMASH keeps its downloads there in a
// folder of its own, within a fixed allowance, and never formats or touches anything else: if the filesystem cannot be
// opened as it stands, there is simply no cache.
static bool fs_ok = false;
static uint32_t cache_bytes = 0;
static int cache_files = 0, cache_hits = 0, cache_writes = 0, cache_evictions = 0;
static const uint32_t CACHE_MAX_BYTES = 1536UL * 1024UL, CACHE_KEEP_FREE = 512UL * 1024UL;
static const time_t CACHE_STALE_S = 30L * 24L * 3600L;      // older than this: fetch a fresh copy when the network allows

// How much of the filesystem is free. Working it out walks the whole filesystem, which takes a third of a second or
// more, so it is done only here, on the feed task, when our files change: never from the loop that draws the screen.
// (The status page used to ask each time, and every request froze the sweep.)
static uint32_t fs_free_bytes = 0;
static uint32_t fsFree() { return fs_free_bytes = LittleFS.totalBytes() - LittleFS.usedBytes(); }

static uint32_t hashText(const String &s) { uint32_t h = 2166136261u; for (size_t i = 0; i < s.length(); i++) h = (h ^ (uint8_t)s[i]) * 16777619u; return h; }

static void cacheSetup() {
  fs_ok = LittleFS.begin(false, "/fs", 6, "storage");       // false: never format
  if (!fs_ok) return;
  LittleFS.mkdir("/rm");
  File dir = LittleFS.open("/rm");
  if (!dir || !dir.isDirectory()) { fs_ok = false; return; }
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) { cache_bytes += f.size(); cache_files++; }
  fsFree();
}

// Reads a kept file into PSRAM. `stale` says it is old enough to be worth replacing.
static bool cacheRead(const char *path, uint8_t *&data, int &len, bool &stale) {
  stale = false;
  if (!fs_ok) return false;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  len = (int)f.size();
  time_t written = f.getLastWrite(), now = time(nullptr);
  bool ok = len > 0 && len <= 300000 && (data = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM)) != nullptr;
  if (ok && (int)f.read(data, len) != len) { heap_caps_free(data); data = nullptr; ok = false; }
  f.close();
  if (ok) { cache_hits++; stale = now > 1700000000 && written > 1700000000 && now - written > CACHE_STALE_S; }
  return ok;
}

static void cacheRemove(const char *path) {
  if (!fs_ok) return;
  File f = LittleFS.open(path, "r");
  if (!f) return;
  uint32_t size = f.size();
  f.close();
  if (LittleFS.remove(path)) { cache_bytes -= size > cache_bytes ? cache_bytes : size; if (cache_files) cache_files--; fs_free_bytes += size; }   // near enough until the next count
}

static bool cacheEvictOldest() {
  File dir = LittleFS.open("/rm");
  if (!dir) return false;
  String oldest; time_t when = 0;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    time_t w = f.getLastWrite();
    if (!oldest.length() || w < when) { oldest = String("/rm/") + f.name(); when = w; }
  }
  if (!oldest.length()) return false;
  cacheRemove(oldest.c_str());
  cache_evictions++;
  return true;
}

static void cacheWrite(const char *path, const uint8_t *data, int len) {
  if (!fs_ok || len <= 0 || (uint32_t)len > CACHE_MAX_BYTES / 4) return;
  cacheRemove(path);                                 // replacing a stale copy
  for (int guard = 0; guard < 64; guard++) {         // make room within our allowance, leaving the rest of the filesystem alone
    uint32_t free_bytes = fsFree();
    if (cache_bytes + (uint32_t)len <= CACHE_MAX_BYTES && free_bytes >= CACHE_KEEP_FREE + (uint32_t)len) break;
    if (!cacheEvictOldest()) return;
  }
  if (cache_bytes + (uint32_t)len > CACHE_MAX_BYTES || fs_free_bytes < CACHE_KEEP_FREE + (uint32_t)len) return;
  File f = LittleFS.open(path, "w");
  if (!f) return;
  bool ok = (int)f.write(data, len) == len;
  f.close();
  if (ok) { cache_bytes += len; cache_files++; cache_writes++; fs_free_bytes -= (uint32_t)len > fs_free_bytes ? fs_free_bytes : (uint32_t)len; }
  else LittleFS.remove(path);
}

// A download, or the kept copy of it. A stale copy is replaced if the network obliges and used if it does not.
static bool fetchCached(const char *path, const String &url, uint8_t *&data, int &len, bool keep, bool &from_cache) {
  bool stale = false;
  from_cache = cacheRead(path, data, len, stale);
  if (from_cache && !stale) return true;
  uint8_t *fresh_data = nullptr; int fresh_len = 0;
  if (WiFi.status() == WL_CONNECTED && fetchBytes(url, fresh_data, fresh_len)) {
    if (from_cache) heap_caps_free(data);
    data = fresh_data; len = fresh_len; from_cache = false;
    if (keep) cacheWrite(path, data, len);
    return true;
  }
  return from_cache;
}

// ---- map underlay (needs PSRAM) ----
// Tiles are fetched over HTTPS as PNG, decoded one at a time, and composed into a picture the radar draws over. Raw
// tiles are kept in memory while the device is up, so changing range and coming back does not download them again.
static String map_url = "https://tile.openstreetmap.org/{z}/{x}/{y}.png";
static char map_credit[28] = "(c) OpenStreetMap";
static MapImage *map_front = nullptr, *map_back = nullptr;   // front is on screen; back is being built
static uint16_t *tile_px = nullptr;                          // one decoded tile
static uint8_t *tile_raw = nullptr;                          // working memory for decoding it
static PNG *png = nullptr;
static int map_tiles_fetched = 0, map_tiles_failed = 0, map_decode_failed = 0, map_missing = -1;
static uint32_t map_built_ms = 0;
static String map_built_for;

struct RawTile { int z, x, y; uint8_t *data; int len; };
static RawTile raw_tiles[64];
static int raw_next = 0;

static int pngLine(PNGDRAW *d) {
  if (d->y >= 0 && d->y < TILE_SIZE) png->getLineAsRGB565(d, tile_px + d->y * TILE_SIZE, PNG_RGB565_LITTLE_ENDIAN, 0xffffffff);
  return 1;
}

static bool fetchBytes(const String &url, uint8_t *&data, int &len) {
  bool ok = false;
  if (getLink(url) == 200) {
    HTTPClient &http = links[myLink()]->http;
    len = http.getSize();
    if (len > 0 && len <= 300000 && (data = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM)) != nullptr) {
      // Read until it is all here. A tile arrives in bursts, so a single read with the stream's short timeout gives up early.
      Stream &in = http.getStream();
      int got = 0;
      uint32_t deadline = millis() + 15000;
      while (got < len && millis() < deadline) {
        int avail = in.available();
        if (avail > 0) got += (int)in.readBytes(data + got, min(avail, len - got));
        else if (!http.connected()) break;
        else delay(2);
      }
      ok = got == len;
      if (!ok) { heap_caps_free(data); data = nullptr; }
    }
  }
  doneLink(ok);
  return ok;
}

// Unpacks with the routine in the chip's ROM. Its 11 KB of tables go in the fast memory if there is plenty.
struct RomInflater : Inflater {
  tinfl_decompressor *d;
  bool begun = false;
  RomInflater() {
    const bool plenty = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > 80 * 1024;
    d = (tinfl_decompressor *)heap_caps_malloc(sizeof(tinfl_decompressor), plenty ? MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT : MALLOC_CAP_SPIRAM);
  }
  ~RomInflater() { heap_caps_free(d); }
  bool feed(const uint8_t *in, size_t n, bool more, uint8_t *out, size_t size, size_t &pos) override {
    if (!d) return false;
    if (!begun) { tinfl_init(d); begun = true; }
    size_t took = n, made = size - pos;
    const int s = tinfl_decompress(d, in, &took, out, out + pos, &made,
                                   TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | (more ? TINFL_FLAG_HAS_MORE_INPUT : 0));
    pos += made;
    return s == TINFL_STATUS_DONE || (more && s == TINFL_STATUS_NEEDS_MORE_INPUT);
  }
};

static bool quickDecode(const RawTile &t, uint8_t *raw, uint16_t *out) {
  RomInflater inflater;
  return raw && quickTile(t.data, t.len, inflater, raw, out);
}

static void tilePath(char (&path)[48], int z, int x, int y) { snprintf(path, sizeof path, "/rm/t%08x_%d_%d_%d", (unsigned)hashText(map_url), z, x, y); }

// The tile as it was downloaded: from memory, from flash, or (if `online`) from the network.
static RawTile *rawTile(int z, int x, int y, bool online) {
  for (RawTile &r : raw_tiles) if (r.data && r.z == z && r.x == x && r.y == y) return &r;
  uint8_t *data = nullptr; int len = 0;
  char path[48];
  tilePath(path, z, x, y);
  if (online) {
    String url = map_url;
    url.replace("{z}", String(z)); url.replace("{x}", String(x)); url.replace("{y}", String(y)); url.replace("{s}", "a");
    bool cached = false, keep;
    { Lock lock; keep = !watch.away; }                       // a visit to an emergency somewhere is not worth keeping
    if (!fetchCached(path, url, data, len, keep, cached)) { map_tiles_failed++; return nullptr; }
    if (!cached) map_tiles_fetched++;
  } else {
    bool stale;
    if (!cacheRead(path, data, len, stale)) return nullptr;
  }
  RawTile *t = &raw_tiles[raw_next]; raw_next = (raw_next + 1) % (int)(sizeof raw_tiles / sizeof raw_tiles[0]);
  if (t->data) heap_caps_free(t->data);
  *t = RawTile{z, x, y, data, len};
  return t;
}

struct DeviceTiles : TileSource {
  float range_km = 0;                                        // what the map is being made for
  const uint16_t *tile(int z, int x, int y) override {
    if (radar.range_km != range_km) return nullptr;            // no longer wanted: on to the new one
    RawTile *t = rawTile(z, x, y, true);
    if (!t) return nullptr;
    if (quickDecode(*t, tile_raw, tile_px)) return tile_px;
    bool ok = png->openRAM(t->data, t->len, pngLine) == PNG_SUCCESS;
    if (ok) {
      ok = png->getWidth() == TILE_SIZE && png->getHeight() == TILE_SIZE && png->decode(nullptr, 0) == PNG_SUCCESS;
      png->close();
    }
    if (!ok) {                                               // do not keep a tile we cannot read, in memory or in flash
      map_decode_failed++; heap_caps_free(t->data); t->data = nullptr;
      char path[48];
      tilePath(path, z, x, y);
      cacheRemove(path);
    }
    return ok ? tile_px : nullptr;
  }
};
static DeviceTiles device_tiles;

static bool mapSetup() {
  if (map_front) return true;
  if (!psramOk()) return false;
  void *a = heap_caps_malloc(sizeof(MapImage), MALLOC_CAP_SPIRAM), *b = heap_caps_malloc(sizeof(MapImage), MALLOC_CAP_SPIRAM);
  void *p = heap_caps_malloc(sizeof(PNG), MALLOC_CAP_SPIRAM);
  tile_px = (uint16_t *)heap_caps_malloc(TILE_SIZE * TILE_SIZE * 2, MALLOC_CAP_SPIRAM);
  tile_raw = (uint8_t *)heap_caps_malloc(QUICK_RAW_BYTES, MALLOC_CAP_SPIRAM);
  if (!a || !b || !p || !tile_px || !tile_raw) return false;
  map_front = new (a) MapImage(); map_back = new (b) MapImage(); png = new (p) PNG();
  return true;
}

static String mapKey(double lat, double lon, float range, MapStyle style, int detail) {
  return String(lat, 4) + "," + String(lon, 4) + "," + String(range, 0) + "," + String((int)style) + "," + String(detail) + "," + map_url;
}

// The caller holds the radar lock.
static String wantedMap() { return mapKey(radar.home_lat, radar.home_lon, radar.range_km, radar.set.map_style, radar.set.map_detail); }

// The new map in map_back goes on screen. The caller holds the radar lock.
static void showMap(const String &key, int missing) {
  MapImage *t = map_front; map_front = map_back; map_back = t;
  map_back->version = map_front->version;           // keep the two counters in step so every rebuild looks new
  radar.map = map_front;
  snprintf(radar.map_credit, sizeof radar.map_credit, "%s", map_credit);
  map_missing = missing; map_built_ms = millis(); map_built_for = key;
}

// Whoever is working on map_back and the kept tiles has this set; nobody else touches them.
static std::atomic<bool> map_busy{false};
struct MapWork { MapWork() { while (map_busy.exchange(true)) vTaskDelay(1); } ~MapWork() { map_busy = false; } };

// A map whose tiles are all kept is built at once: at the start while the panel and Wi-Fi are being started, by both
// cores, so that it is there when the screen lights up, and when the range changes, without waiting
// for the feed task to finish its round. If anything is missing it is left to the feed task.
struct EarlyMap {
  MapPlan *plan = nullptr;
  String key;
  SemaphoreHandle_t tiles_mu = nullptr;                          // the kept tiles, and reading them from flash
  double lat, lon;
  float range;
  MapStyle style;
  int detail;
  bool drawing;                                                  // frames are being drawn meanwhile: one core, and little of the inner memory
  std::atomic<int> next{0}, working{0};
  std::atomic<bool> failed{false};
};
static EarlyMap early;
static const uint32_t EARLY_WAIT_MS = 1500;                      // since the start: no longer than this is the screen kept dark for it

static void earlyMapTask(void *first) {
  if (first) {                                                   // it plans the work, and at the start has the other core join in
    planMap(*early.plan, *map_back, early.lat, early.lon, early.range, early.style, early.detail);
    if (early.plan->tiles() > (int)(sizeof raw_tiles / sizeof raw_tiles[0])) early.failed = true;      // or one would push another out
    else if (!early.drawing) {
      early.working++;
      if (xTaskCreatePinnedToCore(earlyMapTask, "map", 6144, nullptr, 1, nullptr, 1) != pdPASS) early.working--;
    }
  }
  uint16_t *px = (uint16_t *)heap_caps_malloc(TILE_SIZE * TILE_SIZE * 2, MALLOC_CAP_SPIRAM);
  uint8_t *raw = (uint8_t *)heap_caps_malloc(QUICK_RAW_BYTES, MALLOC_CAP_SPIRAM);
  if (!px || !raw) early.failed = true;
  for (int i; !early.failed && (i = early.next++) < early.plan->tiles();) {
    int x, y;
    if (!early.plan->where(i, x, y)) continue;
    xSemaphoreTake(early.tiles_mu, portMAX_DELAY);
    const RawTile *t = rawTile(early.plan->zoom, x, y, false);
    xSemaphoreGive(early.tiles_mu);
    if (t && quickDecode(*t, raw, px)) drawMapTile(*map_back, *early.plan, i, px);
    else early.failed = true;
  }
  heap_caps_free(px); heap_caps_free(raw);
  if (--early.working == 0) {                                    // the last one out
    if (!early.failed) {
      finishMap(*map_back, 0);
      Lock lock;
      if (early.key == wantedMap()) showMap(early.key, 0);       // (the range may have moved on meanwhile)
    }
    heap_caps_free(early.plan); early.plan = nullptr;
    map_busy = false;
  }
  vTaskDelete(nullptr);
}

// False if the map is being worked on already: ask again later. The caller holds the radar lock (or nothing else runs yet).
static bool startEarlyMap(bool drawing) {
  if (!radar.set.map) return true;
  if (map_busy.exchange(true)) return false;
  bool started = false;
  if (!early.tiles_mu) early.tiles_mu = xSemaphoreCreateMutex();
  if (mapSetup() && early.tiles_mu && (early.key = wantedMap()) != map_built_for &&
      (early.plan = (MapPlan *)heap_caps_malloc(sizeof(MapPlan), drawing ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) != nullptr) {
    early.lat = radar.home_lat; early.lon = radar.home_lon; early.range = radar.range_km;
    early.style = radar.set.map_style; early.detail = radar.set.map_detail; early.drawing = drawing;
    early.next = 0; early.failed = false; early.working = 1;
    started = xTaskCreatePinnedToCore(earlyMapTask, "map", 6144, &early, 1, nullptr, 0) == pdPASS;
  }
  if (!started) { heap_caps_free(early.plan); early.plan = nullptr; map_busy = false; }
  return true;
}

// Rebuild the map when home, range, style or source changes, and retry now and then while tiles are missing.
static void updateMap() {
  double lat, lon; float range; MapStyle style; bool want; int detail;
  { Lock lock; lat = radar.home_lat; lon = radar.home_lon; range = radar.range_km; style = radar.set.map_style; want = radar.set.map; detail = radar.set.map_detail; }
  if (!want) return;
  MapWork work;
  if (!mapSetup()) return;
  String key = mapKey(lat, lon, range, style, detail);
  if (key == map_built_for && (map_missing == 0 || millis() - map_built_ms < 60000)) return;   // be gentle on the tile server
  static bool been_online = false;
  been_online = been_online || WiFi.status() == WL_CONNECTED;
  device_tiles.range_km = range;
  int missing = composeMap(*map_back, device_tiles, lat, lon, range, style, detail);
  if (missing && !been_online) return;                // starting up, not all kept: no half map, and no minute's wait once Wi-Fi is up
  Lock lock;
  if (key == wantedMap()) showMap(key, missing);
}

// ---- airline logos (needs PSRAM) ----
// None are built in. If the settings give an address pattern, each airline's logo is fetched the first time one of its
// aircraft is highlighted, shrunk to size and kept in memory until the device restarts.
static String logo_url;
static int logos_loaded = 0, logos_missing = 0;

struct DeviceLogos : LogoSource {
  enum State : uint8_t { EMPTY, WANTED, LOADED, MISSING };
  struct Entry { char icao[4]; State state; Logo *logo; };
  Entry entries[24] = {};
  int next = 0;

  const Logo *logo(const char *icao) override {            // called while drawing, with the radar lock held
    if (!logo_url.length() || !psramOk()) return nullptr;
    for (Entry &e : entries)
      if (e.state != EMPTY && strcmp(e.icao, icao) == 0) return e.state == LOADED ? e.logo : nullptr;
    Entry &e = entries[next]; next = (next + 1) % (int)(sizeof entries / sizeof entries[0]);   // reuse the oldest slot
    snprintf(e.icao, sizeof e.icao, "%s", icao);
    e.state = WANTED;                                      // its picture, if it had one, is reused when the new one loads
    return nullptr;
  }
  void forgetAll() { for (Entry &e : entries) e.state = EMPTY; }
};
static DeviceLogos device_logos;

struct LogoJob { uint8_t *rgba; int w, h; bool ok; };

// One decoded line of a PNG, whatever kind it is, as red, green, blue, alpha.
static int logoLine(PNGDRAW *d) {
  LogoJob *j = (LogoJob *)d->pUser;
  if (d->y < 0 || d->y >= j->h || d->iWidth > j->w) return 1;
  uint8_t *out = j->rgba + (size_t)d->y * j->w * 4;
  const uint8_t *s = d->pPixels;
  switch (d->iPixelType) {
    case PNG_PIXEL_INDEXED:                                // 1, 2, 4 or 8 bits a pixel, most significant first
      for (int x = 0; x < d->iWidth; x++) {
        int idx;
        if (d->iBpp == 8) idx = s[x];
        else { int per = 8 / d->iBpp, shift = 8 - d->iBpp * (x % per + 1); idx = (s[x / per] >> shift) & ((1 << d->iBpp) - 1); }
        const uint8_t *c = d->pPalette + idx * 3;
        out[0] = c[0]; out[1] = c[1]; out[2] = c[2]; out[3] = d->iHasAlpha ? d->pPalette[768 + idx] : 255;
        out += 4;
      }
      break;
    case PNG_PIXEL_TRUECOLOR_ALPHA:
      if (d->iBpp != 8) { j->ok = false; return 0; }
      memcpy(out, s, (size_t)d->iWidth * 4);
      break;
    case PNG_PIXEL_TRUECOLOR:
      if (d->iBpp != 8) { j->ok = false; return 0; }
      for (int x = 0; x < d->iWidth; x++, out += 4, s += 3) { out[0] = s[0]; out[1] = s[1]; out[2] = s[2]; out[3] = 255; }
      break;
    case PNG_PIXEL_GRAY_ALPHA:
      if (d->iBpp != 8) { j->ok = false; return 0; }
      for (int x = 0; x < d->iWidth; x++, out += 4, s += 2) { out[0] = out[1] = out[2] = s[0]; out[3] = s[1]; }
      break;
    case PNG_PIXEL_GRAYSCALE:
      if (d->iBpp != 8) { j->ok = false; return 0; }
      for (int x = 0; x < d->iWidth; x++, out += 4) { out[0] = out[1] = out[2] = s[x]; out[3] = 255; }
      break;
    default: j->ok = false; return 0;
  }
  return 1;
}

static void fetchOneLogo() {
  char icao[4] = "";
  String tmpl;
  { Lock lock;
    tmpl = logo_url;
    for (DeviceLogos::Entry &e : device_logos.entries) if (e.state == DeviceLogos::WANTED) { memcpy(icao, e.icao, sizeof icao); break; } }
  if (!icao[0] || !tmpl.length() || !mapSetup()) return;   // mapSetup() also makes the PNG decoder
  String url = tmpl;
  url.replace("{icao}", icao);
  uint8_t *data = nullptr; int len = 0;
  Logo *made = nullptr;
  char path[40];
  bool cached = false, online = WiFi.status() == WL_CONNECTED;
  snprintf(path, sizeof path, "/rm/l%08x_%s", (unsigned)hashText(tmpl), icao);
  if (fetchCached(path, url, data, len, true, cached)) {
    if (png->openRAM(data, len, logoLine) == PNG_SUCCESS) {
      LogoJob job{nullptr, png->getWidth(), png->getHeight(), true};
      if (job.w >= 1 && job.h >= 1 && job.w <= 320 && job.h <= 320 && (job.rgba = (uint8_t *)heap_caps_calloc((size_t)job.w * job.h, 4, MALLOC_CAP_SPIRAM)) != nullptr) {
        if (png->decode(&job, 0) == PNG_SUCCESS && job.ok) {
          made = (Logo *)heap_caps_malloc(sizeof(Logo), MALLOC_CAP_SPIRAM);
          if (made && !makeLogo(job.rgba, job.w, job.h, *made)) { heap_caps_free(made); made = nullptr; }
        }
        heap_caps_free(job.rgba);
      }
      png->close();
    }
    heap_caps_free(data);
    if (!made) cacheRemove(path);                            // not a picture we can use: do not keep it
  }
  if (!made && !online) return;                              // no network yet: that is not the same as having no logo
  Lock lock;
  for (DeviceLogos::Entry &e : device_logos.entries) {
    if (e.state != DeviceLogos::WANTED || strcmp(e.icao, icao) != 0) continue;
    if (e.logo) { heap_caps_free(e.logo); e.logo = nullptr; }
    e.logo = made; made = nullptr;
    e.state = e.logo ? DeviceLogos::LOADED : DeviceLogos::MISSING;   // an airline with no logo there is not asked for again
    if (e.logo) logos_loaded++; else logos_missing++;
  }
  if (made) heap_caps_free(made);
}

// What the screen can do without for a moment: the map, logos, the weather and routes. Some of these sites take seconds.
static void lookUp() {
  updateMap(); fetchOneLogo();                               // these can work from the kept copies before Wi-Fi is up
  if (WiFi.status() != WL_CONNECTED) return;
  if (!live_mode || feed_ok_ms || feed_errors) lookupZone();   // the first positions go before it: starting two secure connections at once slows both
  if (route_cache && live_mode) lookupRoutes();
}

static void lookupTask(void *) {
  lookup_task = xTaskGetCurrentTaskHandle();
  while (map_busy) vTaskDelay(1);
  for (;;) {
    const bool offline = WiFi.status() != WL_CONNECTED;
    const uint32_t began = millis(), seen = feed_ok_ms, every = (uint32_t)constrain(refresh_s, 2, 300) * 1000UL;
    if (!link_wanted) lookUp();
    closeLink();                                             // the next question is often for another site
    // Until there are new positions, which may bring new callsigns, or it is time anyway.
    while (link_wanted || (millis() - began < every && feed_ok_ms == seen && !(offline && WiFi.status() == WL_CONNECTED))) {
      vTaskDelay(pdMS_TO_TICKS(100));
      if (!offline && !link_wanted) updateMap();             // a new range does not wait for the next round
    }
  }
}

static bool feedTooNear() { Lock lock; return feedRadiusNm(radar.feedRangeKm()) > asked_nm; }

static void feedTask(void *) {
  const bool alone = !psramOk();                             // no memory for a second connection: one task does it all
  fresh = (Aircraft *)heap_caps_malloc(sizeof(Aircraft) * MAX_AIRCRAFT, psramOk() ? MALLOC_CAP_SPIRAM : MALLOC_CAP_DEFAULT);
  for (int i = 0; fresh && i < MAX_AIRCRAFT; i++) new (&fresh[i]) Aircraft();
  for (;;) {
    const uint32_t began = millis();
    const bool offline = WiFi.status() != WL_CONNECTED;
    if (link_wanted) { closeLink(); vTaskDelay(pdMS_TO_TICKS(100)); continue; }
    if (fresh && route_cache && live_mode && !offline) pollFeed();
    if (!offline) watchWorld();
    if (alone) lookUp();
    uint32_t every = (uint32_t)constrain(refresh_s, 2, 300) * 1000UL, took = millis() - began;
    if (!live_mode || every > 30000 || WiFi.status() != WL_CONNECTED) closeLink();    // not worth the memory
    uint32_t rest = feedRestMs(every, took, live_mode ? feed_refusals : 0, esp_random());
    // A wider range has aircraft that have not been asked for yet: that does not wait.
    for (uint32_t from = millis(); millis() - from < rest && !link_wanted && !(live_mode && feedTooNear()) && !(offline && WiFi.status() == WL_CONNECTED); )
      vTaskDelay(pdMS_TO_TICKS(min<uint32_t>(50, rest)));
  }
}

// ---- Wi-Fi ----
// The hotspot's own address. Not the usual 192.168.4.1: Android can take a private address in answer to its sign-in check
// to mean "no internet", and then the setup page never pops up. 192.0.2.0/24 is reserved for documentation (RFC 5737), so
// it does not count as private there and is nobody's real address either.
#define AP_IP "192.0.2.1"
static DNSServer dns;
static bool portal = false, mdns_up = false;
static char ap_name[24] = "RadarMASH-setup";
static uint32_t wifi_ok_since = 0, wifi_lost_since = 0, wifi_retry_ms = 0, portal_hold_until = 0;
static uint32_t joined_told_ms = 0;                 // when the setup page was told that the join worked (0: not yet)
static int scan_wait = 0;
static struct {
  enum State { IDLE, JOINING, JOINED, FAILED } state = IDLE;
  char ssid[33] = "", kept[33] = "";
  uint32_t started = 0;
  wifi_config_t old, wanted;                        // what to go back to if the new details do not work, and the new details
  bool had_old = false;
} join_req;
static volatile int join_refusals = 0;              // how firmly the network has turned the new password down: 10 is a no
static char hunt_ssid[33] = "";                     // the known network being tried (see startHunt), and whether that
static volatile int hunt_drops = 0;                 // try has come to nothing
static void onWifiLost(arduino_event_id_t, arduino_event_info_t info) {
  const wifi_event_sta_disconnected_t &d = info.wifi_sta_disconnected;
  if (d.reason != WIFI_REASON_ASSOC_LEAVE && (!d.ssid_len || (d.ssid_len == strlen(hunt_ssid) && memcmp(d.ssid, hunt_ssid, d.ssid_len) == 0)))
    hunt_drops = hunt_drops + 1;                    // (leaving is our own doing, and may be the network before this one)
  switch (d.reason) {                               // which one a wrong password gives depends on the router
    case WIFI_REASON_AUTH_FAIL: join_refusals = join_refusals + 10; break;           // a plain no
    case WIFI_REASON_MIC_FAILURE: case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: join_refusals = join_refusals + 5; break;    // a wrong password, or once in a while a bad signal
    case WIFI_REASON_AUTH_EXPIRE: join_refusals = join_refusals + 1; break;          // some routers: over and over, 25 times a second
    default: break;
  }
}

// New Wi-Fi details are tried from memory only. They are written to the device's store only once they have worked, so
// a wrong password or a mistyped name can never replace details that do work. (An earlier version stored first and
// tried to put the old ones back on failure; the put-back was refused while the radio was busy, and the radar was left
// knowing only the bad details.)
static void tryWifi(const wifi_config_t &c, bool remember) {
  esp_wifi_disconnect();
  esp_wifi_set_storage(remember ? WIFI_STORAGE_FLASH : WIFI_STORAGE_RAM);
  wifi_config_t copy = c;
  esp_wifi_set_config(WIFI_IF_STA, &copy);
  if (c.sta.ssid[0]) esp_wifi_connect();
}
static void dropWifi() {                            // leave the network and the details in hand; what is stored stays
  tryWifi({}, false);
  esp_wifi_set_storage(WIFI_STORAGE_FLASH);
}

// Write details that have just worked to the device's store. The driver writes only what differs from the copy it has in
// memory, and these are already there from being tried: saving them as they are reports success and stores nothing. So
// put something else in memory first. Empty details are written the same way, to forget the network.
static char wifi_stored[33] = "";                   // the name of the network in that store
static bool rememberWifi(const wifi_config_t &c) {
  wifi_config_t other = {}, copy = c;
  strlcpy((char *)other.sta.ssid, "-", sizeof other.sta.ssid);
  strlcpy((char *)other.sta.password, "not-a-password", sizeof other.sta.password);
  other.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  esp_wifi_set_config(WIFI_IF_STA, &other);
  esp_wifi_set_storage(WIFI_STORAGE_FLASH);
  if (esp_wifi_set_config(WIFI_IF_STA, &copy) != ESP_OK) return false;
  memcpy(wifi_stored, c.sta.ssid, 32);
  return true;
}

static bool savedWifi(char *ssid_out) {             // the network the driver has in hand: the one it is on, or is trying
  wifi_config_t wc = {};
  if (esp_wifi_get_config(WIFI_IF_STA, &wc) != ESP_OK || !wc.sta.ssid[0]) return false;
  memcpy(ssid_out, wc.sta.ssid, 32); ssid_out[32] = 0;
  return true;
}

// ---- the networks it knows ----
// The driver's store holds one network. The list of all the known ones, up to NETWORKS_MAX, is kept beside the settings
// in RadarMASH's own store, and the driver's store goes on holding the one joined last: that is where the original
// firmware and RadarMASH up to 0.3.0 look, and so they still find a network that works.
static Preferences prefs;                           // RadarMASH's own store (NVS, under its own name)
static SavedNetworks known;
static bool storeKnown(const SavedNetworks &list) {
  uint8_t buf[NETWORKS_BYTES_MAX];
  size_t n = networksToBytes(list, buf, sizeof buf);
  if (!n || prefs.putBytes("networks", buf, n) != n) return false;
  known = list;
  return true;
}
// Details that have worked go in the list, unless they are there already. True if the list changed. (If it cannot be
// saved it is still the list until the next start, when the driver's store gives this network back.)
static bool provenWifi(const wifi_config_t &c) {
  char ssid[33] = "", pass[65] = "";                // in the driver's copy a full-length name or password has no zero byte after it
  memcpy(ssid, c.sta.ssid, 32); memcpy(pass, c.sta.password, 64);
  SavedNetworks next = known;
  Kept k = next.keep(ssid, pass, true);
  if (k == Kept::Full) {                            // (only after another firmware has joined one more: joining from here is refused when full)
    next.remove(NETWORKS_MAX - 1);
    k = next.keep(ssid, pass, true);
  }
  if (k != Kept::Yes) return false;
  if (!storeKnown(next)) known = next;
  return true;
}
// On a network: note that its details work, and make it the one in the driver's store.
static void wifiWorked(const wifi_config_t &c) {
  if (!c.sta.ssid[0]) return;
  if (provenWifi(c) || strncmp(wifi_stored, (const char *)c.sta.ssid, 32) != 0) rememberWifi(c);
}
static void loadKnown() {
  uint8_t buf[NETWORKS_BYTES_MAX];
  networksFromBytes(buf, prefs.getBytes("networks", buf, sizeof buf), known);
  // What the driver's store holds joins the list: it is the one network of a radar that ran 0.3.0 or the original
  // firmware until now, and whichever put it there has been on it.
  wifi_config_t stored = {};
  if (esp_wifi_get_config(WIFI_IF_STA, &stored) != ESP_OK || !stored.sta.ssid[0]) return;
  memcpy(wifi_stored, stored.sta.ssid, 32);
  provenWifi(stored);
}
static void tryKnown(const SavedNetwork &k) {
  wifi_config_t c = {};
  memcpy(c.sta.ssid, k.ssid, strlen(k.ssid)); memcpy(c.sta.password, k.pass, strlen(k.pass));
  tryWifi(c, false);
}

// Looking for a known network. With more than one to choose from, a look round first for which are in range; then each
// is tried in turn, the strongest first, and those not seen after them (a network that hides its name never is). The
// driver's own retrying is off meanwhile: it knows only the one network it has in hand, and the radio will not look
// round while it is busy with that.
// All of this takes the radio off the hotspot's channel, a few seconds for the look round and for each network that
// turns out not to be there. So with the hotspot up, the ones not seen get their turn only every fourth time: a phone
// has to be able to find the hotspot and join it in between.
static struct {
  enum State { IDLE, LOOKING, TRYING } state = IDLE;
  uint8_t order[NETWORKS_MAX];
  int count = 0, at = 0;
  uint32_t started = 0, rounds = 0;
} hunt;
static void startHunt(uint32_t now) {
  wifi_retry_ms = now;
  if (!known.count) return;
  WiFi.setAutoReconnect(false);
  esp_wifi_disconnect();
  hunt.count = 0; hunt.started = now; hunt.state = hunt.LOOKING;
  if (known.count == 1 || WiFi.scanNetworks(true) == WIFI_SCAN_FAILED) hunt.count = joinOrder(known, nullptr, hunt.order);   // nothing to choose, or no way to
}
static void stopHunt(uint32_t now) {
  if (hunt.state == hunt.IDLE) return;
  hunt.state = hunt.IDLE;
  hunt_ssid[0] = 0;
  wifi_retry_ms = now;
  WiFi.setAutoReconnect(!portal);                   // (with the hotspot up it stays off: see startPortal)
}
static void huntTick(uint32_t now) {
  if (hunt.state == hunt.IDLE) return;
  if (WiFi.status() == WL_CONNECTED) { stopHunt(now); return; }
  if (portal && WiFi.softAPgetStationNum() > 0) {   // somebody has come to the hotspot: get the radio back to them at once
    esp_wifi_scan_stop();
    esp_wifi_disconnect();
    stopHunt(now);
    return;
  }
  if (hunt.state == hunt.LOOKING) {
    if (!hunt.count) {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING && !waited(now, hunt.started, 10000)) return;
      int rssi[NETWORKS_MAX], seen = 0;
      for (int &r : rssi) r = NOT_SEEN;
      for (int i = 0; i < n; i++) {
        int k = known.find(WiFi.SSID(i).c_str());
        if (k < 0) continue;
        if (rssi[k] == NOT_SEEN) seen++;
        if (WiFi.RSSI(i) > rssi[k]) rssi[k] = WiFi.RSSI(i);
      }
      WiFi.scanDelete();                            // not kept for the setup page: memory is short
      hunt.count = joinOrder(known, rssi, hunt.order);
      if (portal && n >= 0 && hunt.rounds++ % 4) hunt.count = seen;
    }
    hunt.at = -1;
  } else if (!hunt_drops && !waited(now, hunt.started, 15000)) return;   // this one is still being tried
  if (++hunt.at < hunt.count) {
    const SavedNetwork &k = known.net[hunt.order[hunt.at]];
    hunt.state = hunt.TRYING; hunt.started = now;
    memcpy(hunt_ssid, k.ssid, sizeof hunt_ssid);
    hunt_drops = 0;
    tryKnown(k);
    return;
  }
  stopHunt(now);                                    // none of them: wifiTick() starts another look later
  if (!portal) tryKnown(known.net[hunt.order[0]]);  // and until then the driver keeps retrying the likeliest
}

static void showPortalNotes(bool show) {            // the setup instructions on the radar's own screen
  boot_note[0] = note2[0] = note3[0] = 0;
  if (!show) return;
  snprintf(boot_note, sizeof boot_note, "%s", join_req.state == join_req.JOINING ? "joining Wi-Fi" : join_req.state == join_req.FAILED ? "could not join Wi-Fi" : "Wi-Fi setup");
  snprintf(note2, sizeof note2, "join %s", ap_name);
  snprintf(note3, sizeof note3, "then open " AP_IP);
}
static void startPortal() {
  if (portal) return;
  WiFi.setAutoReconnect(false);                     // looking for a network takes the radio off the hotspot, which can drop a phone: see wifiTick()
  WiFi.mode(WIFI_AP_STA);
  IPAddress ap_ip;
  ap_ip.fromString(AP_IP);
  WiFi.softAPConfig(ap_ip, ap_ip, IPAddress(255, 255, 255, 0));
  WiFi.softAP(ap_name);                             // open, so it can be joined from any phone; see viaSetupAp()
  delay(100);
  dns.start(53, "*", WiFi.softAPIP());              // every name resolves here, which makes phones pop the page up
  portal = true;
  joined_told_ms = 0;
  showPortalNotes(true);
}
static void stopPortal() {
  if (!portal) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  portal = false;
  if (join_req.state == join_req.FAILED) join_req.state = join_req.IDLE;
  showPortalNotes(false);
}
// True for a request that came in over the setup hotspot rather than the home network.
static bool viaSetupAp() { return portal && server.client().localIP() == WiFi.softAPIP(); }

static void wifiTick(uint32_t now) {
  bool up = WiFi.status() == WL_CONNECTED;
  if (portal) dns.processNextRequest();
  if (up) {
    if (!wifi_ok_since) {
      wifi_ok_since = now | 1;
      if (portal) showPortalNotes(false);                                  // joined: the hotspot stays up only until the page has heard
      wifi_config_t on = {};                                               // (a network asked for from the page is seen to below)
      if (join_req.state != join_req.JOINING && esp_wifi_get_config(WIFI_IF_STA, &on) == ESP_OK) wifiWorked(on);
    }
    wifi_lost_since = 0;
    if (!mdns_up) {
      mdns_up = MDNS.begin("radarmash");                                   // reachable as radarmash.local
      configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");             // certificates have dates, so the clock must be right
    }
  } else {
    if (!wifi_lost_since) {
      wifi_lost_since = now | 1;
      if (portal) showPortalNotes(true);                                   // lost again before the hotspot closed
    }
    wifi_ok_since = 0;
  }
  if (join_req.state == join_req.JOINING) {
    if (up) {
      join_req.state = join_req.JOINED;
      wifiWorked(join_req.wanted);                                         // it works: now remember it
      join_req.had_old = false;                                            // these are the details to go back to from now on
      memset(&join_req.wanted, 0, sizeof join_req.wanted);
    } else if (join_refusals >= 10 || (int32_t)(now - join_req.started) > 20000) {
      join_req.state = join_req.FAILED;
      if (portal) {
        WiFi.setAutoReconnect(false);
        portal_hold_until = now + 5UL * 60UL * 1000UL;                     // time to type it again, even if the old network is back at once
        showPortalNotes(true);
      }
      memset(&join_req.wanted, 0, sizeof join_req.wanted);
      if (join_req.had_old) tryWifi(join_req.old, true);                   // back to what worked (still in the store, untouched)
      else dropWifi();                                                     // or the next try would take them for details that worked
      wifi_retry_ms = now;
    }
    return;
  }
  if (portal && up && joined_told_ms && (int32_t)(now - joined_told_ms) > 3000) stopPortal();   // joined, and the page has said so: done
  if (portal && up && waited(now, wifi_ok_since, 45000) && (int32_t)(now - portal_hold_until) > 0) stopPortal();   // back on a network with nobody told (the known one returned, or the page went away)
  huntTick(now);
  bool hunting = hunt.state != hunt.IDLE;
  if (!portal && !up && !hunting && waited(now, wifi_lost_since, 60000)) startPortal();   // the network has gone: offer setup, keep trying
  // Still on no network: look for the known ones again. With the hotspot up, only while nobody is using it. Without it
  // the driver is retrying the network it was on, which is all there is to do if that is the only one; with others to
  // choose from it gets 20 seconds first.
  bool may_look = portal ? WiFi.softAPgetStationNum() == 0 : known.count > 1 && waited(now, wifi_lost_since, 20000);
  if (!up && !hunting && may_look && waited(now, wifi_retry_ms, 30000)) startHunt(now);
}

// Put the setup hotspot up for five minutes while still on the home network, to try the setup page from a phone.
static void hWifiPortal() {
  touch();
  portal_hold_until = millis() + 5UL * 60UL * 1000UL;
  startPortal();
  server.send(200, "application/json", String("{\"ap\":\"") + ap_name + "\",\"minutes\":5}");
}
static void hWifiPage() { server.send_P(200, "text/html", WIFI_HTML); }
static void hWifiScan() {
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED || (server.hasArg("fresh") && n != WIFI_SCAN_RUNNING)) {
    // The radio will not scan while it is busy trying to join a network, and when the known network is wrong or gone it
    // is always trying. Stop that first; the retry in wifiTick() starts it again later.
    if (WiFi.status() != WL_CONNECTED && join_req.state != join_req.JOINING) { stopHunt(millis()); esp_wifi_disconnect(); wifi_retry_ms = millis(); }
    WiFi.scanDelete();
    n = WiFi.scanNetworks(true) == WIFI_SCAN_FAILED ? WIFI_SCAN_FAILED : WIFI_SCAN_RUNNING;
  }
  String j = String("{\"scanning\":") + (n == WIFI_SCAN_RUNNING || n == WIFI_SCAN_FAILED ? "true" : "false") + ",\"networks\":[";   // failed: the page asks again
  int listed = 0;
  for (int i = 0; i < n && listed < 20; i++) {
    String name = WiFi.SSID(i);
    if (!name.length()) continue;                                          // hidden networks have no name to show
    bool stronger = false;
    for (int k = 0; k < n; k++)                                            // one entry per name: the strongest
      if (k != i && WiFi.SSID(k) == name && (WiFi.RSSI(k) > WiFi.RSSI(i) || (WiFi.RSSI(k) == WiFi.RSSI(i) && k < i))) stronger = true;
    if (stronger) continue;
    char esc[80];
    jsonEscape(name.c_str(), esc, sizeof esc);
    j += String(listed++ ? "," : "") + "{\"ssid\":\"" + esc + "\",\"rssi\":" + String(WiFi.RSSI(i)) + ",\"secure\":" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "false" : "true") + "}";
  }
  server.send(200, "application/json", j + "]}");
}
static void hWifiJoin() {
  touch();
  String body = server.arg("plain");
  char ssid[33], pass[65];
  if (!parseWifiRequest(body.c_str(), body.length(), ssid, pass)) { server.send(400, "application/json", "{\"error\":\"bad request\"}"); return; }
  if (known.find(ssid) < 0 && known.count >= NETWORKS_MAX) { server.send(409, "application/json", "{\"error\":\"full\"}"); return; }   // no room to remember it
  stopHunt(millis());
  // Only a network it is on now is one to go back to: off every network, the details in hand are just the last ones
  // tried. (And while joining, they are the untried ones.)
  if (join_req.state != join_req.JOINING)
    join_req.had_old = WiFi.status() == WL_CONNECTED && esp_wifi_get_config(WIFI_IF_STA, &join_req.old) == ESP_OK && join_req.old.sta.ssid[0] != 0;
  join_req.kept[0] = 0;
  if (join_req.had_old) { memcpy(join_req.kept, join_req.old.sta.ssid, 32); join_req.kept[32] = 0; }
  memcpy(join_req.ssid, ssid, sizeof join_req.ssid);
  join_req.started = millis(); join_req.state = join_req.JOINING;
  joined_told_ms = 0;
  if (portal) showPortalNotes(true);
  memset(&join_req.wanted, 0, sizeof join_req.wanted);
  memcpy(join_req.wanted.sta.ssid, ssid, strlen(ssid));
  memcpy(join_req.wanted.sta.password, pass, strlen(pass));
  memset(pass, 0, sizeof pass);
  server.send(200, "application/json", "{\"ok\":true}");
  delay(100);                                                              // let the reply out before the radio moves
  WiFi.setAutoReconnect(true);
  join_refusals = 0;
  tryWifi(join_req.wanted, false);                                         // from memory only, until it has worked
}
// Forget every saved network and put the setup hotspot up, leaving every other setting alone: for a radar that is moving
// house or changing hands. Open to the same callers as joining a network, which can replace the saved details anyway.
static void hWifiForget() {
  touch();
  stopHunt(millis());
  if (WiFi.status() != WL_CONNECTED) esp_wifi_disconnect();                // (the driver takes no new details while it is busy joining)
  wifi_config_t none = {};
  if (!rememberWifi(none) || !storeKnown(SavedNetworks())) { server.send(500, "application/json", "{\"error\":\"could not clear the saved Wi-Fi details\"}"); return; }
  memset(&join_req.old, 0, sizeof join_req.old);
  memset(&join_req.wanted, 0, sizeof join_req.wanted);
  join_req.ssid[0] = join_req.kept[0] = 0;
  join_req.had_old = false;
  join_req.state = join_req.IDLE;
  server.send(200, "application/json", String("{\"ok\":true,\"ap\":\"") + ap_name + "\"}");
  delay(100);                                                              // let the reply out before the radio moves
  esp_wifi_disconnect();
  startPortal();
  showPortalNotes(true);                                                   // (the hotspot may have been up already, saying something else)
}
// The saved networks, for the Wi-Fi page: names only.
static void hWifiSaved() {
  char on[33] = "", buf[NETWORKS_JSON_MAX];
  bool up = WiFi.status() == WL_CONNECTED && savedWifi(on);
  networksToJson(known, up ? known.find(on) : -1, buf, sizeof buf);
  server.send(200, "application/json", buf);
}
// Save a network without joining it: one that is somewhere else, for a radar that will be taken there. Its details
// stay unproven until the radar first joins it, and cannot replace details that have worked.
static void hWifiSave() {
  touch();
  String body = server.arg("plain");
  char ssid[33], pass[65];
  if (!parseWifiRequest(body.c_str(), body.length(), ssid, pass)) { server.send(400, "application/json", "{\"error\":\"bad request\"}"); return; }
  SavedNetworks next = known;
  Kept k = next.keep(ssid, pass, false);
  memset(pass, 0, sizeof pass);
  // (A network being joined just now has its place spoken for, if it is new.)
  if (k == Kept::Yes && next.count >= NETWORKS_MAX && join_req.state == join_req.JOINING && next.find(join_req.ssid) < 0) k = Kept::Full;
  if (k == Kept::Full || k == Kept::Proven) { server.send(409, "application/json", k == Kept::Full ? "{\"error\":\"full\"}" : "{\"error\":\"proven\"}"); return; }
  if (k == Kept::Yes && !storeKnown(next)) { server.send(500, "application/json", "{\"error\":\"could not save the Wi-Fi details\"}"); return; }
  server.send(200, "application/json", "{\"ok\":true}");
}
// Remove one saved network and keep the rest. If the radar is on it, it leaves and looks for the others.
static void hWifiRemove() {
  touch();
  String body = server.arg("plain");
  int i = networkToRemove(body.c_str(), body.length(), known);
  if (i < 0) { server.send(400, "application/json", "{\"error\":\"bad request\"}"); return; }
  stopHunt(millis());                                                      // (its order goes by places in the list)
  if (WiFi.status() != WL_CONNECTED) esp_wifi_disconnect();                // (the driver takes no new details while it is busy joining)
  char gone[33], on[33] = "";
  memcpy(gone, known.net[i].ssid, sizeof gone);
  bool in_hand = savedWifi(on) && strcmp(on, gone) == 0;
  SavedNetworks next = known;
  next.remove(i);
  // Out of the driver's store first: left there, it would be back in the list at the next start. If the radar is on
  // another network, that one takes its place there (and stays the one in hand).
  wifi_config_t instead = {};
  if (!in_hand && WiFi.status() == WL_CONNECTED) esp_wifi_get_config(WIFI_IF_STA, &instead);
  if ((strcmp(wifi_stored, gone) == 0 && !rememberWifi(instead)) || !storeKnown(next)) { server.send(500, "application/json", "{\"error\":\"could not remove the Wi-Fi details\"}"); return; }
  if (strncmp((const char *)join_req.old.sta.ssid, gone, 32) == 0) join_req.had_old = false;   // nor is it one to go back to
  server.send(200, "application/json", "{\"ok\":true}");
  if (!in_hand) return;
  delay(100);                                                              // let the reply out before the radio moves
  dropWifi();
  if (!known.count) { startPortal(); showPortalNotes(true); }
  else if (!portal) startHunt(millis());
}
static void hWifiStatus() {
  static const char *names[] = {"idle", "joining", "joined", "failed"};
  char a[80], b[80];
  jsonEscape(join_req.ssid, a, sizeof a); jsonEscape(join_req.kept, b, sizeof b);
  server.send(200, "application/json", String("{\"state\":\"") + names[join_req.state] + "\",\"ssid\":\"" + a + "\",\"ip\":\"" + WiFi.localIP().toString() +
                                         "\",\"kept\":\"" + (join_req.state == join_req.FAILED ? b : "") + "\"}");
  if (join_req.state == join_req.JOINED && !joined_told_ms && viaSetupAp()) joined_told_ms = millis() | 1;
}

// ---- firmware update over Wi-Fi: POST the raw image, as the stock firmware's updater takes it ----
static struct { bool active, dry, failed, begun, ok; esp_ota_handle_t h; size_t total; String msg; mbedtls_sha256_context sha; uint8_t digest[32]; } ota;

static void otaFail(const String &m) { if (!ota.failed) { ota.failed = true; ota.msg = m; } }
static void otaRaw(bool dry) {                      // dry comes from the route: query arguments are not parsed yet at this point
  HTTPRaw &r = server.raw();
  last_activity_ms = millis();
  if (r.status == RAW_START) {
    if (ota.begun) esp_ota_abort(ota.h);
    ota.active = true; ota.dry = dry; ota.failed = false; ota.begun = false; ota.ok = false; ota.total = 0; ota.msg = "";
    if (viaSetupAp()) otaFail("updates are not accepted over the setup hotspot");   // it is open: anyone nearby could be on it
    else if (!keyOk(api_key_now, server.header("X-Key").c_str())) otaFail("the control key is needed (send it as an X-Key header)");
    mbedtls_sha256_init(&ota.sha); mbedtls_sha256_starts(&ota.sha, 0);
  } else if (r.status == RAW_WRITE) {
    if (ota.failed || !r.currentSize) return;
    if (ota.total == 0) {
      if (r.currentSize < 24 || r.buf[0] != 0xE9) return otaFail("not an ESP app image");
      if (r.buf[12] != 0x09 || r.buf[13] != 0x00) return otaFail("image is not for ESP32-S3");
      if (!other_p) return otaFail("no other slot");
      if (!ota.dry) {
        if (!confirmed() && !confirmSelf()) return otaFail("could not confirm running image; flash untouched");
        esp_err_t e = esp_ota_begin(other_p, OTA_WITH_SEQUENTIAL_WRITES, &ota.h);
        if (e != ESP_OK) return otaFail(String("esp_ota_begin ") + esp_err_to_name(e));
        ota.begun = true;
      }
    }
    if (ota.total + r.currentSize > other_p->size) return otaFail("image larger than slot");
    esp_task_wdt_reset();                             // a long upload is one long call from the main loop: it is alive
    mbedtls_sha256_update(&ota.sha, r.buf, r.currentSize);
    if (ota.begun) { esp_err_t e = esp_ota_write(ota.h, r.buf, r.currentSize); if (e != ESP_OK) return otaFail(String("esp_ota_write ") + esp_err_to_name(e)); }
    ota.total += r.currentSize;
  } else if (r.status == RAW_END) {
    mbedtls_sha256_finish(&ota.sha, ota.digest); mbedtls_sha256_free(&ota.sha);
    if (ota.begun) {
      esp_err_t e = ota.failed ? (esp_ota_abort(ota.h), ESP_FAIL) : esp_ota_end(ota.h);     // esp_ota_end checks the image
      ota.begun = false;
      if (!ota.failed && e != ESP_OK) otaFail(String("image failed verification: ") + esp_err_to_name(e));
      if (!ota.failed) { e = esp_ota_set_boot_partition(other_p); if (e != ESP_OK) otaFail(String("set boot ") + esp_err_to_name(e)); }
    }
    if (!ota.failed && ota.total == 0) otaFail("empty upload");
    ota.ok = !ota.failed;
  } else {
    if (ota.begun) { esp_ota_abort(ota.h); ota.begun = false; }
    mbedtls_sha256_free(&ota.sha);
    otaFail("upload aborted");
  }
}
static void hOtaRaw() { otaRaw(false); }
static void hOtaDryRaw() { otaRaw(true); }
static void hOtaDone() {
  last_activity_ms = millis();
  if (!ota.active) { server.send(400, "application/json", "{\"ok\":false,\"msg\":\"no body; POST the raw image\"}"); return; }
  ota.active = false;
  char hex[65]; for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", ota.digest[i]);
  String j = String("{\"ok\":") + (ota.ok ? "true" : "false") + ",\"dry\":" + (ota.dry ? "true" : "false") + ",\"bytes\":" + String(ota.total);
  j += String(",\"sha256\":\"") + (ota.ok ? hex : "") + "\",\"slot\":\"" + (other_p ? other_p->label : "none") + "\",\"msg\":\"" + ota.msg + "\"";
  j += String(",\"rebooting\":") + (ota.ok && !ota.dry ? "true" : "false") + "}";
  server.send(ota.ok ? 200 : 500, "application/json", j);
  if (ota.ok && !ota.dry) { delay(500); ESP.restart(); }
}

// ---- settings ----
// One Config holds everything the settings page can change. It is saved as JSON in the device's key-value store (NVS),
// under RadarMASH's own name, a few seconds after the last change so a dragged slider is one write, not fifty.
static Config cfg;
static bool cfg_dirty = false;
static uint32_t cfg_dirty_ms = 0;
static uint32_t fps = 0;

static void applyConfig() {                         // caller holds the lock (or nothing else is running yet)
  watch.comeHome(radar);                            // settings are about home: if the scope is away at an emergency, come back
  clock_auto = cfg.utc_auto; clock_offset_min = cfg.utc_offset_min;
  // The weather service is only asked when something needs it: the clock's zone, the weather page or dimming by the sun.
  zone_wanted = cfg.home_set && (cfg.utc_auto || cfg.set.page_weather || cfg.night == 1); zone_lat = cfg.home_lat; zone_lon = cfg.home_lon;
  pages.wx_wanted = zone_wanted; pages.units = cfg.units; pages.overhead_km = cfg.overhead_km;
  snprintf(pages.airport, sizeof pages.airport, "%s", cfg.board_airport);
  snprintf(api_key_now, sizeof api_key_now, "%s", cfg.api_key);
  snprintf(visitor_types, sizeof visitor_types, "%s", cfg.visitor_types);
  page_cycle_s = cfg.page_cycle_s;
  radar.pages = &pages;
  bool was_live = live_mode, moved = radar.home_lat != cfg.home_lat || radar.home_lon != cfg.home_lon;
  radar.set = cfg.set;
  radar.set.units = cfg.units;
  radar.home_lat = cfg.home_lat; radar.home_lon = cfg.home_lon;
  radar.range_km = cfg.range_km;
  refresh_s = cfg.refresh_s; include_ground = cfg.include_ground; verify_certs = cfg.verify_certs;
  feed_url = cfg.feed_url;                          // (also undoes any automatic swap to the other feed)
  map_url = cfg.map_url;
  if (logo_url != cfg.logo_url) { logo_url = cfg.logo_url; device_logos.forgetAll(); }   // a different source: start again
  snprintf(map_credit, sizeof map_credit, "%s", cfg.map_credit);
  snprintf(radar.map_credit, sizeof radar.map_credit, "%s", cfg.map_credit);
  live_mode = cfg.wantsLive();
  if (was_live != live_mode || moved) { radar.count = 0; radar.selected = -1; feed_count = -1; feed_ok_ms = 0; }   // a different sky
  brightness = cfg.brightness * 1023 / 100;
}
// The backlight follows the setting, or the night setting when it is night. Called on a change and once a second.
static bool night_now = false;
static void applyBacklight() {
  int clock_min; Weather wx;
  { Lock lock; clock_min = radar.clock_min; wx = pages.wx; }
  night_now = isNight(cfg.night, clock_min, wx, cfg.night_start_min, cfg.night_end_min);
  int want = (night_now ? cfg.night_brightness : cfg.brightness) * 1023 / 100;
  if (want != brightness) setBacklight(want);
}
static void markDirty() { cfg_dirty = true; cfg_dirty_ms = millis(); }

static size_t currentConfigJson(char *buf, size_t n, bool for_saving = false) {   // caller holds the lock
  cfg.set = radar.set;                                   // the button changes these behind the page's back
  if (!watch.away) cfg.range_km = radar.range_km;        // (the range while away at an emergency is not the user's choice)
  return configToJson(cfg, buf, n, for_saving);          // only the saved copy holds the control key
}
static uint32_t saved_sum = 0;
static float saved_range = 0, saved_own = 0;             // the range in the saved settings, and the one kept by itself, which counts
static uint32_t sumOf(const char *p, size_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ (uint8_t)*p++) * 16777619u; return h; }
static void saveConfigIfDue() {
  if (!cfg_dirty || millis() - cfg_dirty_ms < 3000) return;
  char buf[CONFIG_JSON_MAX];
  size_t n;
  float range;
  {
    Lock lock;
    currentConfigJson(buf, sizeof buf, true);
    range = cfg.range_km; cfg.range_km = saved_range;    // the range has a place of its own: saving everything takes 65 ms, and the sweep stops for it
    n = configToJson(cfg, buf, sizeof buf, true);
    cfg.range_km = range;
  }
  const uint32_t sum = sumOf(buf, n);                    // nothing changed (a page switch, say): spare the flash a write
  if (n && sum != saved_sum) { prefs.putString("config", buf); saved_sum = sum; }
  if (range != saved_own) { prefs.putFloat("range", range); saved_own = range; }
  cfg_dirty = false;
}
static void loadConfig() {
  prefs.begin("radarmash", false);
  String saved = prefs.getString("config", "");
  if (saved.length()) configFromJson(saved.c_str(), saved.length(), cfg);
  saved_sum = sumOf(saved.c_str(), saved.length());
  saved_range = saved_own = cfg.range_km;
  const float own = prefs.getFloat("range", 0);
  if (own >= 5 && own <= 400) cfg.range_km = saved_own = own;
  applyConfig();
}

// ---- web ----
static void touch() { last_activity_ms = millis(); }
// The control key, if one is set: as ?key=... or an X-Key header. Sends the refusal itself.
static bool allowed() {
  if (!api_key_now[0]) return true;
  String k = server.hasArg("key") ? server.arg("key") : server.header("X-Key");
  if (keyOk(api_key_now, k.c_str())) return true;
  server.send(401, "application/json", "{\"error\":\"key needed\"}");
  return false;
}
static void ok() { server.send(200, "text/plain", "ok"); }

// Timings averaged since the last call: where a frame's time goes, and how much of the screen is being sent.
static void hPerf() {
  uint32_t n = perf_frames ? perf_frames : 1;
  String j = String("{\"frames\":") + String(perf_frames) + ",\"draw_us\":" + String(perf_draw_us / n) + ",\"wait_us\":" + String(perf_wait_us / n) + ",\"diff_us\":" + String(perf_diff_us / n) +
             ",\"send_us\":" + String(perf_send_us / n) + ",\"sent_percent\":" + String(perf_sent_px / n * 100 / (SCREEN_W * SCREEN_H)) + ",\"frame_ms\":" + String(frame_ms) + "}";
  perf_draw_us = perf_wait_us = perf_diff_us = perf_send_us = perf_sent_px = perf_blocks = perf_frames = 0;
  server.send(200, "application/json", j);
}

// How evenly frames follow the panel, since the last call.
static void hPace() {
  const Beat b = beatNow();
  String j = "{\"signal\":" + String(b.on) +
             ",\"refresh_us\":" + String(b.period) + ",\"strays\":" + String(beat.strays) + ",\"jumps\":" + String(beat.jumps) + ",\"planes\":" + String(radar.count) +
             ",\"frames\":" + String(pace_n) + ",\"one\":" + String(pace_steps[1]) + ",\"two\":" + String(pace_steps[2]) + ",\"more\":" + String(pace_steps[3]) +
             ",\"busy_us\":" + String(pace_busy / max<uint32_t>(1, pace_n)) + ",\"worst_us\":" + String(pace_worst) + "}";
  memset(pace_steps, 0, sizeof pace_steps); pace_busy = pace_worst = pace_n = 0;
  server.send(200, "application/json", j);
}

// A repeatable speed test: made-up skies (see bench.h) drawn flat out, so every run draws the same frames and two builds
// can be compared. ?scene= picks one; without it all are run, which takes about half a minute. For each:
//   fps, slow_fps   the average, and the average of the slowest twentieth of the frames: how much it stutters
//   worst_ms        the longest frame
//   picture         a checksum of every frame as sent: if it changes, the drawing changed
// The rest is where the time went, per frame. Switches (sweep=0, labels=0 and so on) show what each part costs. Live data
// stops meanwhile, so this says nothing of what fetching it costs. The screen shows the test while it runs.
struct BenchRun { Radar kept; BenchData data; uint32_t us[BENCH_FRAMES]; };

static String benchOne(const BenchScene &scene, BenchRun &b) {
  ScopeCache *cache = radar.cache;
  radar.~Radar(); new (&radar) Radar();                    // in place: one is too big for the stack
  radar.cache = cache;
  benchStart(radar, scene, b.data);
  for (int i = 0; i < TOGGLE_COUNT; i++) if (server.hasArg(TOGGLES[i].name)) radar.set.*TOGGLES[i].field = server.arg(TOGGLES[i].name) != "0";
  if (server.hasArg("font")) radar.set.font = (uint8_t)max(0, fontIndex(server.arg("font").c_str()));
  if (server.hasArg("glow")) radar.set.sweep_glow = (uint8_t)constrain(server.arg("glow").toInt(), 0, 100);
  if (cache) cache->valid = false;                         // the last scene's map had the same address and version
  const int n = BENCH_FRAMES;
  benchFrame(radar, scene, b.data, 0);
  renderFrame(); renderFrame();                            // two frames to settle, then the ones that count
  while (frames_sent != frames_out) delay(1);
  picture = 2166136261u;
  scope_copy_cy = scope_trail_cy = scope_trail_px = plan_layout_cy = plan_work_cy = draw_trail_cy = draw_icon_cy = draw_label_cy = 0;
  perf_draw_us = perf_wait_us = perf_diff_us = perf_send_us = perf_sent_px = perf_blocks = perf_frames = perf_plan_us = perf_drawn_cells = perf_help_us = perf_help_strips = 0;
  const uint32_t start = micros();
  uint32_t last = start;
  for (int i = 0; i < n; i++) {
    if (i) benchFrame(radar, scene, b.data, i);
    renderFrame();
    const uint32_t now = micros();
    b.us[i] = now - last; last = now;
    esp_task_wdt_reset();
  }
  while (frames_sent != frames_out) delay(1);
  const uint32_t wall = micros() - start;
  std::sort(b.us, b.us + n, [](uint32_t x, uint32_t y) { return x > y; });
  uint32_t slow = 0;
  for (int i = 0; i < n / 20; i++) slow += b.us[i];
  return String("{\"scene\":\"") + scene.name + "\",\"planes\":" + String(scene.planes) + ",\"fps\":" + String(n * 1e6f / wall, 1) +
         ",\"slow_fps\":" + String(n / 20 * 1e6f / slow, 1) + ",\"worst_ms\":" + String(b.us[0] / 1000.0f, 1) +
         ",\"draw_us\":" + String(perf_draw_us / n) + ",\"wait_us\":" + String(perf_wait_us / n) +
         ",\"diff_us\":" + String(perf_diff_us / n) + ",\"send_us\":" + String(perf_send_us / n) + ",\"plan_us\":" + String(perf_plan_us / n) +
         ",\"drawn_cells\":" + String(perf_drawn_cells / n) + ",\"sent_px\":" + String(perf_sent_px / n) + ",\"blocks\":" + String(perf_blocks / n) +
         ",\"copy_us\":" + String(scope_copy_cy / 240 / n) + ",\"trail_us\":" + String(scope_trail_cy / 240 / n) + ",\"trail_px\":" + String(scope_trail_px / n) +
         ",\"layout_us\":" + String(plan_layout_cy / 240 / n) + ",\"work_us\":" + String(plan_work_cy / 240 / n) +
         ",\"trails_us\":" + String(draw_trail_cy / 240 / n) + ",\"icons_us\":" + String(draw_icon_cy / 240 / n) + ",\"labels_us\":" + String(draw_label_cy / 240 / n) +
         ",\"help_us\":" + String(perf_help_us / n) + ",\"help_strips_x10\":" + String(perf_help_strips * 10 / n) +
         ",\"picture\":\"" + String(picture, HEX) + "\"}";
}

static void hBench() {
  touch();
  const String want = server.arg("scene");
  bool known = !want.length();
  for (int i = 0; i < BENCH_SCENE_COUNT; i++) if (want == BENCH_SCENES[i].name) known = true;
  if (!known) { server.send(400, "text/plain", "no such scene"); return; }
  if (server.hasArg("win")) raw_window = server.arg("win") != "0";       // these stay as set until the next restart
  if (server.hasArg("overlap")) overlap = server.arg("overlap") != "0";
  if (server.hasArg("flash")) flash_mode::set(server.arg("flash") != "0");
  if (server.hasArg("fuse")) scope_fuse = server.arg("fuse") != "0";
  if (server.hasArg("glyphs")) glyph_mode = constrain(server.arg("glyphs").toInt(), 0, 2);
  if (server.hasArg("irq")) { while (frames_sent != frames_out) delay(1); irq_send = server.arg("irq") != "0"; }
  if (server.hasArg("cores")) two_cores = server.arg("cores") != "1";
  void *mem = heap_caps_malloc(sizeof(BenchRun), MALLOC_CAP_SPIRAM);
  if (!mem) { server.send(503, "text/plain", "no memory"); return; }
  link_wanted = true;                                      // the feed shares a core with the sender: have it stop first
  for (uint32_t from = millis(); linksOpen() && millis() - from < 20000; ) { delay(20); esp_task_wdt_reset(); }
  String j = "[";
  {
    Lock lock;
    BenchRun *b = new (mem) BenchRun();
    b->kept = radar;
    for (int i = 0; i < BENCH_SCENE_COUNT; i++)
      if (!want.length() || want == BENCH_SCENES[i].name) j += (j.length() > 1 ? "," : "") + benchOne(BENCH_SCENES[i], *b);
    radar = b->kept;
    if (radar.cache) radar.cache->valid = false;
    b->~BenchRun();
  }
  link_wanted = false;
  heap_caps_free(mem);
  server.send(200, "application/json", j + "]");
}

// Reading the status does not count as someone using the device: a page left open polling it must not hold off the
// return to the other firmware. The first few fields are what the settings page shows; the rest is for diagnosis.
static void hStatus() {
  const esp_partition_t *b = esp_ota_get_boot_partition();
  char net[33] = "", net_esc[80];
  savedWifi(net);
  jsonEscape(net, net_esc, sizeof net_esc);
  Lock lock;
  String j = "{\"device\":true,\"version\":\"" FW_VERSION "\"";
  j += ",\"confirmed\":" + String(confirmed() ? "true" : "false");
  j += ",\"live\":" + String(live_mode ? "true" : "false") + ",\"aircraft\":" + String(radar.count);
  j += ",\"feed_age_s\":" + String(feed_ok_ms ? (long)((millis() - feed_ok_ms) / 1000) : -1L) + ",\"feed_error\":\"\"";
  j += ",\"map_missing\":" + String(map_missing < 0 ? 0 : map_missing) + ",\"range_km\":" + String((int)radar.range_km) + ",\"fps\":" + String(fps);
  j += ",\"running\":\"" + String(running_p->label) + "\",\"running_state\":" + String(runningState());
  j += ",\"boot\":\"" + String(b ? b->label : "?") + "\",\"other\":\"" + String(other_p ? other_p->label : "none") + "\",\"arm_err\":" + String((int)arm_err);
  j += ",\"frame_ms\":" + String(frame_ms) + ",\"frames\":" + String(frames) + ",\"brightness\":" + String(brightness);
  j += ",\"feed_count\":" + String(feed_count) + ",\"feed_errors\":" + String(feed_errors) + ",\"lookups\":" + String(lookups) + ",\"second_opinions\":" + String(second_opinions) + ",\"routes_rejected\":" + String(routes_rejected);
  j += ",\"home_set\":" + String(cfg.home_set ? "true" : "false") + ",\"wifi_saved\":" + String(known.count ? "true" : "false");
  j += ",\"wifi\":\"" + String(WiFi.status() == WL_CONNECTED ? net_esc : "") + "\",\"portal\":" + String(portal ? "true" : "false") + ",\"ap\":\"" + String(ap_name) + "\"";
  j += ",\"map\":" + String(radar.map ? "true" : "false") + ",\"map_zoom\":" + String(map_front ? map_front->zoom : -1);
  j += ",\"map_tiles\":" + String(map_tiles_fetched) + ",\"map_tile_failures\":" + String(map_tiles_failed) + ",\"map_decode_failures\":" + String(map_decode_failed);
  j += ",\"time_set\":" + String(time(nullptr) > 1700000000 ? "true" : "false") + ",\"verify_certs\":" + String(verify_certs ? "true" : "false");
  j += ",\"stack_feed\":" + String(feed_task ? (int)uxTaskGetStackHighWaterMark(feed_task) : 0) + ",\"stack_lookup\":" + String(lookup_task ? (int)uxTaskGetStackHighWaterMark(lookup_task) : 0);
  j += ",\"links_opened\":" + String(links_opened) + ",\"links_reused\":" + String(links_reused);
  j += ",\"fail_code\":" + String(fail_code) + ",\"fail_age_s\":" + String(fail_ms ? (int)((millis() - fail_ms) / 1000) : -1);
  j += ",\"logos\":" + String(logos_loaded) + ",\"logos_missing\":" + String(logos_missing);
  j += ",\"fs\":" + String(fs_ok ? "true" : "false") + ",\"cache_files\":" + String(cache_files) + ",\"cache_kb\":" + String(cache_bytes / 1024) + ",\"cache_hits\":" + String(cache_hits);
  j += ",\"cache_writes\":" + String(cache_writes) + ",\"cache_evictions\":" + String(cache_evictions) + ",\"fs_free_kb\":" + String(fs_ok ? (unsigned)(fs_free_bytes / 1024) : 0);
  j += ",\"emergency\":\"" + String(watch.have ? watch.target.callsign : "") + "\",\"away\":" + String(watch.away ? "true" : "false") + ",\"watch_polls\":" + String(watch_polls) + ",\"why_home\":\"" + String(watch.why_home) + "\"";
  j += ",\"page\":\"" + String(pageName((Page)radar.page)) + "\",\"night\":" + String(night_now ? "true" : "false") + ",\"weather\":" + String(pages.wx.have ? "true" : "false") +
       ",\"weather_fetches\":" + String(weather_fetches) + ",\"sightings\":" + String(pages.seen.n) + ",\"key_set\":" + String(api_key_now[0] ? "true" : "false");
  j += ",\"zone_min\":" + String(zone_known ? zone_min : -9999);
  j += ",\"flash_quad\":" + String(flash_mode::fourWire() ? "true" : "false");
  j += ",\"panel_err\":" + String((int)panel_err) + ",\"cache\":" + String(radar.cache ? "true" : "false");
  j += ",\"psram\":" + String(psramOk() ? "true" : "false") + ",\"psram_free\":" + String((unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  j += ",\"reset_reason\":" + String((int)esp_reset_reason()) + ",\"uptime_ms\":" + String(millis());
  j += ",\"heap\":" + String(ESP.getFreeHeap()) + ",\"heap_min\":" + String(ESP.getMinFreeHeap());
  j += ",\"heap_block\":" + String((unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) + ",\"rssi\":" + String(WiFi.RSSI()) + "}";
  server.send(200, "application/json", j);
}

static void hSettingsGet() {
  char buf[CONFIG_JSON_MAX];
  { Lock lock; currentConfigJson(buf, sizeof buf); }
  server.send(200, "application/json", buf);
}
static void hSettingsPost() {
  touch();
  String body = server.arg("plain");
  char buf[CONFIG_JSON_MAX];
  bool good;
  {
    Lock lock;
    cfg.set = radar.set;
    if (!watch.away) cfg.range_km = radar.range_km;
    good = configFromJson(body.c_str(), body.length(), cfg);
    if (good) { applyConfig(); currentConfigJson(buf, sizeof buf); }
  }
  if (!good) { server.send(400, "application/json", "{\"error\":\"not JSON\"}"); return; }
  applyBacklight();
  markDirty();
  server.send(200, "application/json", buf);
}
static void hFonts() { char b[600]; fontsJson(b, sizeof b); server.send(200, "application/json", b); }
static void hPress() { touch(); { Lock lock; doPress(Press::Short, radar, watch, millis()); } ok(); }
static void hDouble() { touch(); { Lock lock; doPress(Press::Double, radar, watch, millis()); } ok(); }
static void hHold() { touch(); { Lock lock; doPress(Press::Long, radar, watch, millis()); } markDirty(); ok(); }
// Emergencies are rare, so this pretends there is one (over New York, where there is always traffic) for three minutes,
// to try the notice and the button.
static void startAlertTest() {
  Aircraft a;
  snprintf(a.hex, sizeof a.hex, "test01"); snprintf(a.callsign, sizeof a.callsign, "TEST7700"); snprintf(a.squawk, sizeof a.squawk, "7700");
  a.lat = 40.64; a.lon = -73.78; a.alt_ft = 12000; a.speed_kt = 250; a.track_deg = 40; a.shape = Shape::Narrow;
  Lock lock;
  watch.comeHome(radar, "test"); watch = Watch(); watch.found(&a, 1); watch_test_until = (millis() + 180000UL) | 1;
}
static void hAlertTest() { touch(); startAlertTest(); ok(); }

// One-line control for other things on the network: /api/do?page=weather&brightness=40 (GET, POST or PUT). Each
// name=value is carried out in turn; the first that makes no sense stops it. See core/control.h for the names.
static void hDo() {
  touch();
  bool changed = false;
  for (int i = 0; i < server.args(); i++) {
    String name = server.argName(i), value = server.arg(i);
    if (name == "key" || name == "plain") continue;
    if (name == "alert" && value == "test") { startAlertTest(); continue; }
    char json[96];
    Cmd c;
    {
      Lock lock;
      c = command(name.c_str(), value.c_str(), radar, watch, millis(), json, sizeof json);
      if (c == Cmd::Settings) {
        cfg.set = radar.set;
        if (!watch.away) cfg.range_km = radar.range_km;
        configFromJson(json, strlen(json), cfg);
        applyConfig();
        changed = true;
      }
    }
    if (c == Cmd::Unknown || c == Cmd::Bad) {
      char esc[40]; jsonEscape(name.substring(0, 16).c_str(), esc, sizeof esc);
      server.send(400, "application/json", String("{\"error\":\"") + (c == Cmd::Unknown ? "no such control: " : "bad value for ") + esc + "\"}");
      if (changed) { applyBacklight(); markDirty(); }
      return;
    }
  }
  applyBacklight();
  markDirty();                                       // (a range or switch may have changed; saving the same thing again is skipped below)
  char j[120];
  { Lock lock; snprintf(j, sizeof j, "{\"ok\":true,\"page\":\"%s\",\"range_km\":%d,\"away\":%s}", pageName((Page)radar.page), (int)radar.range_km, watch.away ? "true" : "false"); }
  server.send(200, "application/json", j);
}

// Exercise the external memory chip: write a pattern across a block, read it back, and time both.
static void hPsramTest() {
  touch();
  if (!psramOk()) { server.send(200, "application/json", "{\"found\":false}"); return; }
  size_t bytes = (size_t)constrain((int)server.arg("mb").toInt(), 1, 6) * 1024 * 1024;
  uint32_t *p = (uint32_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  if (!p) { server.send(200, "application/json", "{\"found\":true,\"alloc\":false}"); return; }
  size_t n = bytes / 4, bad = 0;
  uint32_t t0 = millis();
  for (size_t i = 0; i < n; i++) p[i] = (uint32_t)(i * 2654435761UL) ^ 0xA5A5A5A5UL;
  uint32_t t1 = millis();
  for (size_t i = 0; i < n; i++) bad += p[i] != ((uint32_t)(i * 2654435761UL) ^ 0xA5A5A5A5UL);
  uint32_t t2 = millis();
  heap_caps_free(p);
  server.send(200, "application/json", String("{\"found\":true,\"alloc\":true,\"bytes\":") + String(bytes) + ",\"bad_words\":" + String(bad) +
                                         ",\"write_ms\":" + String(t1 - t0) + ",\"read_ms\":" + String(t2 - t1) + "}");
}
static void hKeep() {                                // "keep this firmware": the same as /stay, for the settings page
  touch();
  bool c = confirmSelf();
  server.send(c ? 200 : 500, "application/json", c ? "{\"confirmed\":true}" : "{\"confirmed\":false}");
}
// Self-test of certificate checking: connect to servers that deliberately present bad certificates (badssl.com exists
// for this) and to one good one. With checking on, only the good one should connect.
static void hPanel() {
  touch();
  const int how = server.arg("redo") == "2" ? 2 : 1;
  const uint32_t before = panel_redone;
  panel_redo = how;
  for (uint32_t from = millis(); panel_redone == before && millis() - from < 3000; ) delay(10);
  server.send(200, "application/json", String("{\"redo\":") + how + ",\"done\":" + (panel_redone != before ? "true" : "false") +
                                         ",\"times\":" + String(panel_redone) + "}");
}
static void hTlsTest() {
  touch();
  link_wanted = true;                                // leave the memory to this
  bool watched = esp_task_wdt_delete(nullptr) == ESP_OK;    // one slow site can outlast the watchdog, which would restart the radar
  for (uint32_t from = millis(); linksOpen() && millis() - from < 20000; ) delay(20);
  static const char *const sites[] = {"https://expired.badssl.com/", "https://self-signed.badssl.com/", "https://wrong.host.badssl.com/",
                                      "https://untrusted-root.badssl.com/", "https://tile.openstreetmap.org/0/0/0.png"};
  String j = String("{\"checking\":") + (verify_certs ? "true" : "false") + ",\"time_set\":" + (time(nullptr) > 1700000000 ? "true" : "false") + ",\"connected\":{";
  for (size_t i = 0; i < sizeof sites / sizeof sites[0]; i++) {
    WiFiClientSecure client;
    secure(client);
    HTTPClient http;
    http.setUserAgent(USER_AGENT);
    http.setConnectTimeout(8000); http.setTimeout(8000);
    int code = http.begin(client, sites[i]) ? http.GET() : -100;
    http.end();
    j += String(i ? "," : "") + "\"" + String(sites[i] + 8) + "\":" + (code > 0 ? "true" : "false");
  }
  link_wanted = false;
  if (watched) esp_task_wdt_add(nullptr);
  server.send(200, "application/json", j + "}}");
}
// "Start this firmware once more, still on trial." Points the boot selector at this image without confirming it, so
// the next start, including one from a power cycle, runs it again as a trial; a reset after that goes back to the other
// firmware as usual. This is how a cold power-on is tested before deciding to keep the firmware.
static void hTrialAgain() {
  touch();
  esp_err_t e = esp_ota_set_boot_partition(running_p);
  const esp_partition_t *b = esp_ota_get_boot_partition();
  server.send(e == ESP_OK ? 200 : 500, "application/json", String("{\"ok\":") + (e == ESP_OK ? "true" : "false") + ",\"next_boot\":\"" + (b ? b->label : "?") +
                                                               "\",\"state\":" + String(runningState()) + ",\"confirmed\":" + (confirmed() ? "true" : "false") + "}");
}
static void hStay() { touch(); bool c = confirmSelf(); server.send(c ? 200 : 500, "text/plain", c ? "confirmed: this image now survives resets" : "confirm failed"); }
static void hStock() {
  touch();
  esp_err_t e = otherHasApp() ? esp_ota_set_boot_partition(other_p) : ESP_FAIL;
  server.send(e == ESP_OK ? 200 : 500, "text/plain", String("next boot: ") + (e == ESP_OK ? other_p->label : "unchanged (other slot has no app)"));
}
static void hReboot() {
  server.send(200, "text/plain", "rebooting");
  cfg_dirty_ms = 0; saveConfigIfDue();                // do not lose a change made a moment ago
  delay(300); ESP.restart();
}
static void hUi() { server.send_P(200, "text/html", ADMIN_HTML); }

void setup() {
  glyph_alloc = [](size_t n) { return psramOk() ? heap_caps_malloc(n, MALLOC_CAP_SPIRAM) : nullptr; };   // else the font as stored
  running_p = esp_ota_get_running_partition();
  other_p = esp_ota_get_next_update_partition(NULL);
  if (other_p && other_p->address == running_p->address) other_p = nullptr;
  if (!confirmed() && otherHasApp()) arm_err = esp_ota_set_boot_partition(other_p);   // any reset from here goes back to the other slot

  if (psramOk()) mbedtls_platform_set_calloc_free(tlsCalloc, free);   // before anything opens a secure connection
  flash_mode::set(true);                                       // four-wire flash reads: the drawing code runs from flash
  radar_mu = xSemaphoreCreateMutex();
  bool icons_ok = false;
  radar.logos = &device_logos;
  cacheSetup();
  loadConfig();                                                // saved settings, before anything is drawn
  if (psramOk()) {                                             // with the external memory, keep the still background ready
    void *mem = heap_caps_malloc(sizeof(ScopeCache), MALLOC_CAP_SPIRAM);
    if (mem) radar.cache = new (mem) ScopeCache();
    uint8_t *icons = (uint8_t *)heap_caps_malloc(ICONS_KEPT * ICON_BYTES, MALLOC_CAP_SPIRAM);
    if (icons) { keepIconsIn(icons, ICONS_KEPT); icons_ok = true; }
  }
  startEarlyMap(false);
  pinMode(PIN_BUZZ, OUTPUT); digitalWrite(PIN_BUZZ, LOW);                              // keep the buzzer quiet, as stock does
  pinMode(PIN_BTN, INPUT_PULLUP);

  // The panel is started before the radio, whose start draws the most current of anything, more so after power is put on,
  // when it calibrates from scratch. After power-on it is started again once the radio is going: a panel started while
  // its supply was dipping showed only stripes until the next restart (#9).
  const bool cold = esp_reset_reason() == ESP_RST_POWERON || esp_reset_reason() == ESP_RST_BROWNOUT;
  panelInit(cold);

  WiFi.mode(WIFI_STA);
  WiFi.setHostname("radarmash");
  WiFi.setSleep(false);                                        // waking the radio three times a second made frames late
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);                         // (WiFi.macAddress() reads zeros this early)
  snprintf(ap_name, sizeof ap_name, "RadarMASH-%02X%02X", mac[4], mac[5]);
  WiFi.onEvent(onWifiLost, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  loadKnown();
  bool have_wifi = known.count > 0;
  if (have_wifi) { startHunt(millis()); huntTick(millis()); }  // the strongest of the networks the device already knows
#ifdef WIFI_SSID
  else { WiFi.begin(WIFI_SSID, WIFI_PASS); have_wifi = true; }   // development build with details compiled in
#endif

  beatBegin();
  if (cold) { delay(300); panelInit(true); }                   // (before the sender task: nothing else is on the wire yet)
  free_q = xQueueCreate(STRIPS, sizeof(uint8_t)); work_q = xQueueCreate(STRIPS + 1, sizeof(StripJob));
  for (uint8_t i = 0; i < STRIPS; i++) xQueueSend(free_q, &i, 0);
  xTaskCreatePinnedToCore(senderTask, "send", 4096, nullptr, 3, nullptr, 0);   // above the helper
  // The helper needs the kept icons and blips: without them a strip works things out again, which both cores cannot share.
  if (radar.cache && icons_ok) xTaskCreatePinnedToCore(helperTask, "draw2", 8192, nullptr, 2, &helper, 0);   // above the feed: sharing evenly with it made frames wait during a fetch
  snprintf(boot_note, sizeof boot_note, have_wifi ? "joining Wi-Fi" : "starting");
  while (map_busy && millis() < EARLY_WAIT_MS) delay(1);   // a kept map is nearly done: let it be in the first picture
  drawFrame(!live_mode);
  ledcAttach(PIN_BL, 20000, 10); setBacklight(brightness);   // the light is off until driven: nothing else turns it on after a cold start

  // What "healthy" means here is that frames keep being drawn, so the watchdog watches the main loop. By default it
  // watches the idle task on the first core instead, but that core is shared by Wi-Fi, the feed, the map and the screen
  // sender, and when several are busy at once (a scan during a map download, say) idle can go unserved for seconds
  // without anything being wrong. That reset the device twice.
  disableCore0WDT();
  // The idle hook still feeds the watchdog, and each failed try printed an error to the serial port: about 5 ms with
  // the first core's interrupts off, at every idle moment.
  esp_log_level_set("*", ESP_LOG_NONE);
  // Before the wait for Wi-Fi: a map kept from last time is on screen while the network is still being joined.
  route_cache = (RouteEntry *)heap_caps_calloc(ROUTES_KEPT, sizeof(RouteEntry), psramOk() ? MALLOC_CAP_SPIRAM : MALLOC_CAP_DEFAULT);
  xTaskCreatePinnedToCore(feedTask, "feed", 8192, nullptr, 1, &feed_task, 0);
  if (psramOk()) xTaskCreatePinnedToCore(lookupTask, "lookup", 8192, nullptr, 1, &lookup_task, 0);

  uint32_t t0 = millis();
  while (have_wifi && WiFi.status() != WL_CONNECTED && (hunt.state != hunt.IDLE || millis() - t0 < 25000)) { huntTick(millis()); drawFrame(!live_mode); }
  boot_note[0] = 0;
  // No network: put up the setup hotspot rather than give up. An unconfirmed image still returns to the other firmware
  // on any reset, or after 30 minutes if nobody uses the hotspot.
  if (WiFi.status() != WL_CONNECTED) {
#ifdef WIFI_SSID
    // Development build: the stored details did not work, so try the compiled-in ones (kept only if they do work).
    memset(&join_req.wanted, 0, sizeof join_req.wanted);
    strlcpy((char *)join_req.wanted.sta.ssid, WIFI_SSID, sizeof join_req.wanted.sta.ssid);
    strlcpy((char *)join_req.wanted.sta.password, WIFI_PASS, sizeof join_req.wanted.sta.password);
    strlcpy(join_req.ssid, WIFI_SSID, sizeof join_req.ssid);
    join_req.had_old = false; join_req.started = millis(); join_req.state = join_req.JOINING;
    tryWifi(join_req.wanted, false);
    uint32_t t1 = millis();
    snprintf(boot_note, sizeof boot_note, "joining Wi-Fi");
    while (WiFi.status() != WL_CONNECTED && millis() - t1 < 20000) drawFrame(!live_mode);
    boot_note[0] = 0;
#endif
    if (WiFi.status() != WL_CONNECTED) startPortal();
  }

  // Anything arriving over the open setup hotspot is sent to the Wi-Fi page; only that page's own calls get through.
  server.addMiddleware([](WebServer &s, Middleware::Callback next) -> bool {
    if (!viaSetupAp() || s.uri() == "/wifi" || s.uri().startsWith("/api/wifi")) return next();
    s.sendHeader("Location", "http://" AP_IP "/wifi");
    s.send(302, "text/plain", "");
    return true;
  });
  server.onNotFound([]() {
    if (viaSetupAp()) { server.sendHeader("Location", "http://" AP_IP "/wifi"); server.send(302, "text/plain", ""); }
    else server.send(404, "text/plain", "not found");
  });
  // With a control key set, only looking is free (the pages themselves and the status); everything that changes
  // something, or tells where the radar is, needs the key. The Wi-Fi setup calls stay open while the setup hotspot is
  // up, or a radar that has lost its network could not be given a new one.
  #define KEYED(h) ([]() { if (allowed()) h(); })
  #define KEYED_UNLESS_SETUP(h) ([]() { if (portal || allowed()) h(); })
  static const char *KEY_HEADER[] = {"X-Key"};
  server.collectHeaders(KEY_HEADER, 1);
  server.on("/wifi", hWifiPage);
  server.on("/api/wifi/scan", KEYED_UNLESS_SETUP(hWifiScan));
  server.on("/api/wifi/status", KEYED_UNLESS_SETUP(hWifiStatus));
  server.on("/api/wifi", HTTP_POST, KEYED_UNLESS_SETUP(hWifiJoin));
  server.on("/api/wifi/saved", HTTP_GET, KEYED_UNLESS_SETUP(hWifiSaved));
  server.on("/api/wifi/saved", HTTP_POST, KEYED_UNLESS_SETUP(hWifiSave));
  server.on("/api/wifi/remove", HTTP_POST, KEYED_UNLESS_SETUP(hWifiRemove));
  server.on("/api/wifi/forget", HTTP_POST, KEYED_UNLESS_SETUP(hWifiForget));
  server.on("/api/wifi/portal", HTTP_POST, KEYED(hWifiPortal));
  server.on("/api/keep", HTTP_POST, KEYED(hKeep));
  server.on("/api/trial-again", HTTP_POST, KEYED(hTrialAgain));
  server.on("/", hUi);
  server.on("/api/status", hStatus);
  server.on("/status", hStatus);                       // older name, kept for scripts
  server.on("/api/settings", HTTP_GET, KEYED(hSettingsGet));
  server.on("/api/settings", HTTP_POST, KEYED(hSettingsPost));
  server.on("/api/fonts", hFonts);
  server.on("/api/do", KEYED(hDo));                    // any method: GET for a Stream Deck, PUT or POST for the tidy-minded
  server.on("/api/press", HTTP_POST, KEYED(hPress));
  server.on("/api/double", HTTP_POST, KEYED(hDouble));
  server.on("/api/hold", HTTP_POST, KEYED(hHold));
  server.on("/api/alert-test", HTTP_POST, KEYED(hAlertTest));
  server.on("/api/reboot", HTTP_POST, KEYED(hReboot));
  server.on("/reboot", KEYED(hReboot));
  server.on("/perf", hPerf);
  server.on("/bench", KEYED(hBench));
  server.on("/pace", KEYED(hPace));
  server.on("/psramtest", KEYED(hPsramTest));
  server.on("/tlstest", KEYED(hTlsTest));
  server.on("/panel", KEYED(hPanel));
  server.on("/stay", KEYED(hStay));
  server.on("/stock", KEYED(hStock));
  server.on("/ota", HTTP_POST, hOtaDone, hOtaRaw);     // (the key is checked as the upload starts: see otaRaw)
  server.on("/ota/dry", HTTP_POST, hOtaDone, hOtaDryRaw);
  server.enableDelay(false);                                   // or every frame with nobody asking waits a millisecond
  server.begin();
  last_activity_ms = millis();
  enableLoopWDT();
}

void loop() {
  server.handleClient();
  uint32_t now = millis();

  const bool held = digitalRead(PIN_BTN) == LOW;             // active low
  static bool was_held = false;
  if (held != was_held) { was_held = held; last_activity_ms = now; }
  Press press = button.feed(held, now);
  if (press == Press::Reset) {                               // five quick presses: forget the control key
    Lock lock;
    cfg.api_key[0] = 0; api_key_now[0] = 0;
    visitors.say("Control key", "removed", now, 6000);
    markDirty();
  } else if (press != Press::None) {
    { Lock lock; doPress(press, radar, watch, now); }
    if (press == Press::Long) markDirty();                   // the range is a setting
  }
  if (button.heldMs(now) > 8000) { snprintf(boot_note, sizeof boot_note, "back to other firmware"); drawFrame(!live_mode); delay(150); goHome(); }

  static float map_range = radar.range_km;
  if (radar.range_km != map_range) { Lock lock; if (startEarlyMap(true)) map_range = radar.range_km; }

  drawFrame(!live_mode);
  if (still) delay(5);                                       // no sense racing round, keeping the feed from the radar lock

  static uint32_t checked_ms = 0, frames_then = 0;
  static bool is_confirmed = false, armed_for_trial = false;
  if (now - checked_ms > 1000) {                                                      // once a second
    fps = (frames - frames_then) * 1000 / (now - checked_ms); frames_then = frames;
    checked_ms = now; is_confirmed = confirmed();                                     // reads flash, so not every frame
    const esp_partition_t *bp = esp_ota_get_boot_partition();
    armed_for_trial = !is_confirmed && bp && bp->address == running_p->address;
    saveConfigIfDue();
    applyBacklight();                                                                 // night falls, or ends
  }
  // Unconfirmed and left alone: go back to the other firmware. Not while armed for another trial start, though: the
  // restart would boot this firmware again and re-arm the other one, quietly undoing the arming. (That happened: the
  // radar was armed for a cold power-on test, sat for half an hour, restarted itself, and the power cycle then went to
  // the other firmware.)
  if (!is_confirmed && !armed_for_trial && now - last_activity_ms > 30UL * 60UL * 1000UL) ESP.restart();
  wifiTick(now);
}
