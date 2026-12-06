#include "camera.h"
#include <M5Unified.h>
#include <esp_camera.h>
#include <img_converters.h>

namespace cam {

static bool s_ok = false;
static SemaphoreHandle_t s_lock = nullptr;
static void motionTask(void*);

bool begin() {
  s_lock = xSemaphoreCreateMutex();
  i2c_port_t port = M5.In_I2C.getPort();
  Serial.printf("[cam] internal I2C port=%d\n", (int)port);

  camera_config_t c = {};
  c.pin_pwdn = -1;
  c.pin_reset = -1;
  c.pin_xclk = -1;  // GC0308 on CoreS3 has its own clock
  c.pin_sccb_sda = 12;
  c.pin_sccb_scl = 11;
  c.pin_d7 = 47; c.pin_d6 = 48; c.pin_d5 = 16; c.pin_d4 = 15;
  c.pin_d3 = 42; c.pin_d2 = 41; c.pin_d1 = 40; c.pin_d0 = 39;
  c.pin_vsync = 46;
  c.pin_href = 38;
  c.pin_pclk = 45;
  c.xclk_freq_hz = 20000000;
  c.ledc_timer = LEDC_TIMER_0;
  c.ledc_channel = LEDC_CHANNEL_0;
  c.pixel_format = PIXFORMAT_RGB565;
  c.frame_size = FRAMESIZE_QVGA;
  c.jpeg_quality = 0;
  c.fb_count = 1;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  // WHEN_EMPTY + holding the single frame buffer between uses stops the capture DMA
  // (and its PSRAM traffic) until we actually want a new frame.
  c.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
  c.sccb_i2c_port = -1;

  M5.In_I2C.release();
  esp_err_t err = esp_camera_init(&c);
  if (err == ESP_OK) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) {
      s->set_hmirror(s, 1);  // selfie view
      s->set_vflip(s, 0);
    }
  }
  // Take the internal bus back for touch / PMIC / RTC / proximity.
  M5.In_I2C.begin(port, GPIO_NUM_12, GPIO_NUM_11);

  s_ok = err == ESP_OK;
  Serial.printf("[cam] %s (0x%x)\n", s_ok ? "ready" : "init failed", err);
  if (s_ok) xTaskCreatePinnedToCore(motionTask, "motion", 4096, nullptr, 0, nullptr, 0);
  return s_ok;
}

// ---- motion detection ----
static constexpr int GW = 16, GH = 12;
static volatile bool s_motion = false;
static volatile uint32_t s_suppressUntil = 0;
static volatile uint16_t s_score = 0;
static volatile uint32_t s_interval = 400;
static volatile bool s_paused = false;
static camera_fb_t* s_held = nullptr;  // frame kept checked out so the sensor DMA idles

// Caller holds s_lock. Returns a fresh frame (and keeps it held afterwards).
static camera_fb_t* freshFrame() {
  if (s_held) {
    esp_camera_fb_return(s_held);  // releasing lets the driver capture the next frame
    s_held = nullptr;
  }
  camera_fb_t* fb = esp_camera_fb_get();
  return fb;
}

static void grid(const camera_fb_t* fb, float* out) {
  const int cw = fb->width / GW, ch = fb->height / GH;
  const uint8_t* px = fb->buf;
  for (int gy = 0; gy < GH; gy++)
    for (int gx = 0; gx < GW; gx++) {
      uint32_t sum = 0, n = 0;
      for (int y = gy * ch; y < (gy + 1) * ch; y += 4)
        for (int x = gx * cw; x < (gx + 1) * cw; x += 4) {
          const uint8_t* p = px + (y * fb->width + x) * 2;
          uint16_t v = (p[0] << 8) | p[1];  // RGB565, big-endian from the sensor
          uint8_t r = (v >> 11) << 3, g = ((v >> 5) & 63) << 2, b = (v & 31) << 3;
          sum += (r * 2 + g * 5 + b) >> 3;
          n++;
        }
      out[gy * GW + gx] = n ? (float)sum / n : 0;
    }
}

static void motionTask(void*) {
  static float prev[GW * GH], cur[GW * GH];
  bool havePrev = false;
  uint32_t lastMotion = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(s_interval));
    if (s_paused) {  // battery saver: no frames at all
      havePrev = false;
      continue;
    }
    camera_fb_t* fb = nullptr;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    fb = freshFrame();
    if (fb) {
      grid(fb, cur);
      s_held = fb;  // keep it: DMA stays idle until the next check
    }
    xSemaphoreGive(s_lock);
    if (!fb) continue;

    // Compare cells after removing the global brightness shift, so auto-exposure
    // and the screen's own glow don't count as movement.
    float mc = 0, mp = 0;
    for (int i = 0; i < GW * GH; i++) { mc += cur[i]; mp += prev[i]; }
    mc /= GW * GH; mp /= GW * GH;
    int changed = 0;
    if (havePrev)
      for (int i = 0; i < GW * GH; i++)
        if (fabsf((cur[i] - mc) - (prev[i] - mp)) > 14) changed++;
    memcpy(prev, cur, sizeof cur);
    havePrev = true;
    s_score = changed;

    uint32_t now = millis();
    // >= 4 of 192 cells, and the scene must not be pitch dark (sensor noise)
    if (changed >= 4 && mc > 12 && (int32_t)(now - s_suppressUntil) > 0 && now - lastMotion > 1000) {
      s_motion = true;
      lastMotion = now;
    }
  }
}

bool takeMotion() {
  bool v = s_motion;
  s_motion = false;
  return v;
}
void suppressMotion(uint32_t ms) { s_suppressUntil = millis() + ms; }
uint16_t motionScore() { return s_score; }
void setMotionInterval(uint32_t ms) { s_interval = ms; }
void pauseMotion(bool paused) { s_paused = paused; }

bool present() { return s_ok; }

bool previewInto(uint8_t* dst, size_t dstLen) {
  if (!s_ok) return false;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  camera_fb_t* fb = freshFrame();
  bool ok = fb && fb->len <= dstLen;
  if (ok) memcpy(dst, fb->buf, fb->len);
  if (fb) s_held = fb;
  xSemaphoreGive(s_lock);
  return ok;
}

bool avatarJpeg(uint8_t** out, size_t* len, int size) {
  if (!s_ok) return false;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  bool ok = false;
  camera_fb_t* fb = freshFrame();
  if (fb) {
    // Crop the centre square of side 200 px (= the guide circle on the preview).
    const int side = 200, x0 = (fb->width - side) / 2, y0 = (fb->height - side) / 2;
    uint8_t* crop = (uint8_t*)ps_malloc(size * size * 2);
    if (crop) {
      for (int y = 0; y < size; y++) {
        const uint8_t* row = fb->buf + ((y0 + y * side / size) * fb->width) * 2;
        for (int x = 0; x < size; x++) {
          const uint8_t* p = row + (x0 + x * side / size) * 2;
          crop[(y * size + x) * 2] = p[0];
          crop[(y * size + x) * 2 + 1] = p[1];
        }
      }
      ok = fmt2jpg(crop, size * size * 2, size, size, PIXFORMAT_RGB565, 85, out, len);
      free(crop);
    }
    s_held = fb;
  }
  xSemaphoreGive(s_lock);
  return ok;
}

bool captureJpeg(uint8_t** out, size_t* len) {
  if (!s_ok) return false;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  bool ok = false;
  // The held frame may be old: release it, then grab a fresh one.
  if (camera_fb_t* fb = freshFrame()) {
    ok = frame2jpg(fb, 80, out, len);
    s_held = fb;
  }
  xSemaphoreGive(s_lock);
  return ok;
}
}  // namespace cam
