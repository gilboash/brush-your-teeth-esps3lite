#pragma once
#include <Arduino.h>

// Non-blocking audio on top of M5.Speaker.
// All WAVs are preloaded into PSRAM at boot, so playback never touches the
// filesystem (the SD card shares SPI with the LCD) and never stalls a frame.
// Missing files fall back to synthesized tones, so the device works with no assets.
namespace audio {

enum Sfx { SFX_CHIME, SFX_POP, SFX_FANFARE, SFX_TAP, SFX_COUNT };

void begin();
void update();  // call every loop: voice queue, ducking, tone sequencer

void startMusic(int kidIndex);  // random /audio/music/*.wav loop
void stopMusic();
void pauseMusic(bool paused);

void sfx(Sfx s);
// Queue a voice line by name, e.g. "zone_2", "start", "done", "kidname_kid1".
// Returns false (and plays nothing) if the file does not exist.
bool voice(const char* name);
void clearVoice();

void setVolume(uint8_t v);
uint8_t volume();
int musicTrackCount();
}  // namespace audio
