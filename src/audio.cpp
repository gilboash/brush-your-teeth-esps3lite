#include "audio.h"
#include "config.h"
#include <M5Unified.h>
#include <vector>

namespace audio {

static constexpr uint8_t CH_MUSIC = 0;
static constexpr uint8_t CH_VOICE = 1;
static constexpr uint8_t CH_SFX = 2;
static constexpr uint8_t CH_TONE = 3;
static constexpr size_t kCacheBudget = 5 * 1024 * 1024;  // PSRAM for preloaded WAVs

struct Clip {
  String name;  // e.g. "voice/zone_2", "sfx/pop", "music/happy"
  uint8_t* data = nullptr;
  size_t len = 0;
};
static std::vector<Clip> s_clips;
static std::vector<int> s_music;  // indices into s_clips
static size_t s_cacheUsed = 0;

static uint8_t s_volume = 160;
static int s_musicClip = -1;
static bool s_musicPaused = false;

static std::vector<int> s_voiceQueue;

struct Tone { uint16_t freq; uint16_t ms; };
static Tone s_tones[24];
static int s_toneCount = 0, s_toneIdx = 0;
static uint32_t s_toneNextAt = 0;

static const Clip* find(const String& name) {
  for (auto& c : s_clips)
    if (c.name == name) return &c;
  return nullptr;
}
static int findIdx(const String& name) {
  for (size_t i = 0; i < s_clips.size(); i++)
    if (s_clips[i].name == name) return i;
  return -1;
}

static void loadDir(const char* dir, const char* prefix) {
  fs::FS* f = storage::fs();
  if (!f) return;
  File d = f->open(dir);
  if (!d || !d.isDirectory()) return;
  for (File e = d.openNextFile(); e; e = d.openNextFile()) {
    String fname = e.name();
    int slash = fname.lastIndexOf('/');
    if (slash >= 0) fname = fname.substring(slash + 1);
    if (e.isDirectory() || !fname.endsWith(".wav") || fname.startsWith(".")) continue;
    size_t sz = e.size();
    if (sz < 44 || s_cacheUsed + sz > kCacheBudget) {
      Serial.printf("[audio] skip %s/%s (%u bytes)\n", dir, fname.c_str(), (unsigned)sz);
      continue;
    }
    uint8_t* buf = (uint8_t*)ps_malloc(sz);
    if (!buf) continue;
    size_t got = e.read(buf, sz);
    if (got != sz || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
      Serial.printf("[audio] bad wav %s/%s\n", dir, fname.c_str());
      free(buf);
      continue;
    }
    Clip c;
    c.name = String(prefix) + "/" + fname.substring(0, fname.length() - 4);
    c.data = buf;
    c.len = sz;
    s_clips.push_back(c);
    s_cacheUsed += sz;
    if (strcmp(prefix, "music") == 0) s_music.push_back(s_clips.size() - 1);
  }
}

void begin() {
  M5.Speaker.begin();
  s_volume = cfg.volume;
  M5.Speaker.setVolume(s_volume);
  for (int ch = 0; ch < 4; ch++) M5.Speaker.setChannelVolume(ch, 255);
  uint32_t t0 = millis();
  loadDir("/audio/sfx", "sfx");
  loadDir("/audio/voice", "voice");
  loadDir("/audio/music", "music");
  Serial.printf("[audio] %u clips (%u music), %u KB in %lu ms\n", (unsigned)s_clips.size(),
                (unsigned)s_music.size(), (unsigned)(s_cacheUsed / 1024), millis() - t0);
}

// Volume 0 = hard mute: never touch the amp at all.
static bool muted() { return s_volume == 0; }

static void playTones(std::initializer_list<Tone> tones) {
  if (muted()) return;
  s_toneCount = 0;
  for (auto& t : tones)
    if (s_toneCount < 24) s_tones[s_toneCount++] = t;
  s_toneIdx = 0;
  s_toneNextAt = 0;
}

void update() {
  uint32_t now = millis();

  // Tone sequencer (fallback SFX)
  if (s_toneIdx < s_toneCount && (int32_t)(now - s_toneNextAt) >= 0) {
    const Tone& t = s_tones[s_toneIdx++];
    if (t.freq) M5.Speaker.tone(t.freq, t.ms, CH_TONE, true);
    s_toneNextAt = now + t.ms;
  }

  // Voice queue: only start when the channel is free so playWav never blocks.
  bool voiceBusy = M5.Speaker.isPlaying(CH_VOICE) > 0;
  if (muted()) s_voiceQueue.clear();
  if (!voiceBusy && !s_voiceQueue.empty()) {
    int idx = s_voiceQueue.front();
    s_voiceQueue.erase(s_voiceQueue.begin());
    M5.Speaker.playWav(s_clips[idx].data, s_clips[idx].len, 1, CH_VOICE, true);
    voiceBusy = true;
  }

  // Duck the music under voice lines.
  M5.Speaker.setChannelVolume(CH_MUSIC, voiceBusy ? 70 : 170);
}

void startMusic(int kidIndex) {
  stopMusic();
  if (s_music.empty()) return;
  // Prefer a track named after the kid (music/<id>), else random.
  s_musicClip = -1;
  if (kidIndex >= 0 && kidIndex < cfg.kidCount)
    s_musicClip = findIdx(String("music/") + cfg.kids[kidIndex].id);
  if (s_musicClip < 0) s_musicClip = s_music[esp_random() % s_music.size()];
  s_musicPaused = false;
  if (muted()) return;
  const Clip& c = s_clips[s_musicClip];
  M5.Speaker.playWav(c.data, c.len, ~0u, CH_MUSIC, true);
}

void stopMusic() {
  M5.Speaker.stop(CH_MUSIC);
  s_musicClip = -1;
  s_musicPaused = false;
}

void pauseMusic(bool paused) {
  if (s_musicClip < 0 || paused == s_musicPaused) return;
  s_musicPaused = paused;
  if (paused) {
    M5.Speaker.stop(CH_MUSIC);
  } else if (!muted()) {
    const Clip& c = s_clips[s_musicClip];
    M5.Speaker.playWav(c.data, c.len, ~0u, CH_MUSIC, true);
  }
}

void sfx(Sfx s) {
  static const char* names[SFX_COUNT] = {"sfx/chime", "sfx/pop", "sfx/fanfare", "sfx/tap"};
  if (muted()) return;
  if (const Clip* c = find(names[s])) {
    M5.Speaker.playWav(c->data, c->len, 1, CH_SFX, true);
    return;
  }
  switch (s) {
    case SFX_CHIME: playTones({{1047, 90}, {1319, 90}, {1568, 180}}); break;
    case SFX_POP:   playTones({{900, 25}, {1500, 35}}); break;
    case SFX_TAP:   playTones({{2000, 15}}); break;
    case SFX_FANFARE:
      playTones({{784, 120}, {0, 30}, {784, 120}, {0, 30}, {784, 120}, {1047, 400},
                 {0, 60}, {932, 150}, {1047, 150}, {1175, 150}, {1568, 600}});
      break;
    default: break;
  }
}

bool voice(const char* name) {
  int idx = findIdx(String("voice/") + name);
  if (idx < 0) return false;
  if (s_voiceQueue.size() < 4) s_voiceQueue.push_back(idx);
  return true;
}

void clearVoice() {
  s_voiceQueue.clear();
  M5.Speaker.stop(CH_VOICE);
}

void setVolume(uint8_t v) {
  bool wasMuted = muted();
  s_volume = v;
  M5.Speaker.setVolume(v);
  if (muted()) {
    M5.Speaker.stop();
    clearVoice();
  } else if (wasMuted && s_musicClip >= 0 && !s_musicPaused) {
    const Clip& c = s_clips[s_musicClip];  // resume music that was "playing" silently
    M5.Speaker.playWav(c.data, c.len, ~0u, CH_MUSIC, true);
  }
}
uint8_t volume() { return s_volume; }
int musicTrackCount() { return s_music.size(); }

}  // namespace audio
