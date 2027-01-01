// rt_audio.cpp - MKOD runtime: the audio engine (MKOD 1.0.7).
//
// miniaudio (github.com/mackron/miniaudio, public domain / MIT-0, vendored in
// runtime/third_party/miniaudio with its LICENSE) is compiled into the runtime:
// it decodes WAV, FLAC, MP3 and OGG Vorbis, mixes any number of voices on the
// default output device and does the 3D positioning. Nothing has to be
// installed and no audio library is linked.
//
// A program gets:
//
//   * `Sound` - a decoded clip. Any number of voices can play it at once
//     (a new voice is created per `play`), each with its own volume, pan,
//     pitch, loop flag and 3D position;
//   * the mixer - the engine mixes every voice that is playing, which is what
//     makes overlapping sounds work;
//   * 3D sound - `set_position` places a voice in the world, `listener` places
//     the ear; the engine attenuates and pans by distance and direction;
//   * `decode_info` - the sample rate, the channel count and the length of a
//     file without opening an output device (tests and asset scanners).
//
// The engine is created on first use. When the machine has no output device
// `mk_audio_engine_valid` stays 0, `play` returns 0 and every other call is a
// no-op, so a program keeps running without sound.
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

std::string g_lastError;
ma_engine g_engine;
bool g_engineReady = false;
bool g_engineTried = false;

void setError(const char* message) {
    g_lastError = message != nullptr ? message : "";
    mk_rt_set_last_error(g_lastError.c_str());
}

bool ensureEngine() {
    if (g_engineReady) return true;
    if (g_engineTried) return false;
    g_engineTried = true;
    if (ma_engine_init(nullptr, &g_engine) != MA_SUCCESS) {
        setError("no audio output device");
        return false;
    }
    g_engineReady = true;
    return true;
}

// A decoded clip plus the voices started from it.
struct Sound {
    std::string path;
    std::vector<float> samples;  // interleaved, `channels` per frame
    ma_uint32 sampleRate = 0;
    ma_uint32 channels = 0;
    ma_uint64 frames = 0;
    double seconds = 0.0;
    struct Voice {
        ma_audio_buffer buffer;
        ma_sound sound;
        bool bufferReady = false;
        bool soundReady = false;
    };
    std::vector<Voice*> voices;
    float volume = 1.0f;
    float pan = 0.0f;
    float pitch = 1.0f;
    bool loop = false;
    bool spatial = false;
    float position[3] = {0.0f, 0.0f, 0.0f};
};

void releaseVoice(Sound::Voice* voice) {
    if (voice == nullptr) return;
    if (voice->soundReady) ma_sound_uninit(&voice->sound);
    if (voice->bufferReady) ma_audio_buffer_uninit(&voice->buffer);
    delete voice;
}

// Decodes a file into memory with miniaudio's decoder (WAV, FLAC, MP3, OGG).
bool decodeFile(const std::string& path, Sound& sound, std::string& error) {
    ma_decoder decoder;
    if (ma_decoder_init_file(path.c_str(), nullptr, &decoder) != MA_SUCCESS) {
        error = "cannot open audio file '" + path + "'";
        return false;
    }
    ma_uint32 channels = 0;
    ma_uint32 sampleRate = 0;
    if (ma_decoder_get_data_format(&decoder, nullptr, &channels, &sampleRate, nullptr, 0) !=
        MA_SUCCESS) {
        ma_decoder_uninit(&decoder);
        error = "cannot read the format of '" + path + "'";
        return false;
    }
    sound.sampleRate = sampleRate;
    sound.channels = channels;
    sound.samples.clear();
    const ma_uint64 chunkFrames = 4096;
    std::vector<float> buffer(static_cast<size_t>(chunkFrames) * channels);
    while (true) {
        ma_uint64 read = 0;
        const ma_result result = ma_decoder_read_pcm_frames(&decoder, buffer.data(), chunkFrames,
                                                            &read);
        if (read > 0) {
            sound.samples.insert(sound.samples.end(), buffer.begin(),
                                 buffer.begin() + static_cast<size_t>(read) * channels);
        }
        if (result != MA_SUCCESS || read < chunkFrames) break;
    }
    ma_decoder_uninit(&decoder);
    if (sound.samples.empty()) {
        error = "'" + path + "' holds no audio frames";
        return false;
    }
    sound.frames = sound.samples.size() / channels;
    sound.seconds = sampleRate > 0 ? static_cast<double>(sound.frames) / sampleRate : 0.0;
    return true;
}

void applyVoiceSettings(Sound& sound, ma_sound* voice) {
    ma_sound_set_volume(voice, sound.volume);
    ma_sound_set_pitch(voice, sound.pitch);
    ma_sound_set_looping(voice, sound.loop ? MA_TRUE : MA_FALSE);
    if (sound.spatial) {
        ma_sound_set_spatialization_enabled(voice, MA_TRUE);
        ma_sound_set_position(voice, sound.position[0], sound.position[1], sound.position[2]);
        ma_sound_set_attenuation_model(voice, ma_attenuation_model_inverse);
    } else {
        ma_sound_set_spatialization_enabled(voice, MA_FALSE);
        ma_sound_set_pan(voice, sound.pan);
    }
}

// Starts one more voice of `sound`; the mixer sums every voice that plays.
Sound::Voice* startVoice(Sound& sound) {
    Sound::Voice* voice = new Sound::Voice();
    ma_audio_buffer_config config =
        ma_audio_buffer_config_init(ma_format_f32, sound.channels, sound.frames,
                                    sound.samples.data(), nullptr);
    if (ma_audio_buffer_init(&config, &voice->buffer) != MA_SUCCESS) {
        delete voice;
        setError("cannot create the audio buffer");
        return nullptr;
    }
    voice->bufferReady = true;
    if (ma_sound_init_from_data_source(&g_engine, &voice->buffer, 0, nullptr, &voice->sound) !=
        MA_SUCCESS) {
        releaseVoice(voice);
        setError("cannot create the sound voice");
        return nullptr;
    }
    voice->soundReady = true;
    applyVoiceSettings(sound, &voice->sound);
    if (ma_sound_start(&voice->sound) != MA_SUCCESS) {
        releaseVoice(voice);
        setError("cannot start the sound");
        return nullptr;
    }
    sound.voices.push_back(voice);
    return voice;
}

// Drops the voices that have finished so a long-running game does not keep
// them around.
void reapVoices(Sound& sound) {
    for (size_t i = 0; i < sound.voices.size();) {
        Sound::Voice* voice = sound.voices[i];
        if (!ma_sound_is_playing(&voice->sound) && !ma_sound_is_looping(&voice->sound)) {
            releaseVoice(voice);
            sound.voices.erase(sound.voices.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

}  // namespace

extern "C" {

// Why the last call failed ("" after a success).
void mk_audio_last_error(void* out) {
    if (out != nullptr) *static_cast<std::string*>(out) = g_lastError;
}

// True when the machine has an output device and the engine is running. The
// engine is created on first use, so this also tries to create it.
int32_t mk_audio_engine_valid() {
    return ensureEngine() ? 1 : 0;
}

// The master volume (0.0 .. 1.0 and beyond, 1.0 is the default).
void mk_audio_master_volume(float volume) {
    if (!ensureEngine()) return;
    ma_engine_set_volume(&g_engine, volume);
}

// Places the ear: every spatial voice is heard from here.
void mk_audio_listener(float x, float y, float z) {
    if (!ensureEngine()) return;
    ma_engine_listener_set_position(&g_engine, 0, x, y, z);
}

// The sample rate, the channel count and the length of an audio file without
// opening an output device.
int32_t mk_audio_decode_info(const char* path, int32_t* sample_rate, int32_t* channels,
                             double* seconds) {
    if (path == nullptr || *path == '\0') return 0;
    Sound probe;
    std::string error;
    if (!decodeFile(path, probe, error)) {
        setError(error.c_str());
        return 0;
    }
    if (sample_rate != nullptr) *sample_rate = static_cast<int32_t>(probe.sampleRate);
    if (channels != nullptr) *channels = static_cast<int32_t>(probe.channels);
    if (seconds != nullptr) *seconds = probe.seconds;
    g_lastError.clear();
    return 1;
}

// Decodes a clip into memory. The engine is only needed to play it, so a
// program can load its sounds before (or without) an output device.
void* mk_audio_sound_load(const char* path) {
    if (path == nullptr || *path == '\0') {
        setError("sound path is empty");
        return nullptr;
    }
    Sound* sound = new Sound();
    sound->path = path;
    std::string error;
    if (!decodeFile(path, *sound, error)) {
        setError(error.c_str());
        delete sound;
        return nullptr;
    }
    g_lastError.clear();
    return sound;
}

void mk_audio_sound_free(void* handle) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    for (Sound::Voice* voice : sound->voices) releaseVoice(voice);
    sound->voices.clear();
    delete sound;
}


// Starts one more voice of the clip; every call mixes another copy, so the
// same sound can overlap with itself. Returns the number of voices playing.
int32_t mk_audio_sound_play(void* handle) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return 0;
    if (!ensureEngine()) return 0;
    reapVoices(*sound);
    if (startVoice(*sound) == nullptr) return 0;
    g_lastError.clear();
    return static_cast<int32_t>(sound->voices.size());
}

// Stops every voice of the clip and releases it: a stopped voice is finished,
// even when it was looping.
void mk_audio_sound_stop(void* handle) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    for (Sound::Voice* voice : sound->voices) {
        if (voice->soundReady) ma_sound_stop(&voice->sound);
    }
    for (Sound::Voice* voice : sound->voices) releaseVoice(voice);
    sound->voices.clear();
}

int32_t mk_audio_sound_playing(void* handle) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return 0;
    reapVoices(*sound);
    return sound->voices.empty() ? 0 : 1;
}

// How many voices of the clip are alive right now.
int32_t mk_audio_sound_voices(void* handle) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return 0;
    reapVoices(*sound);
    return static_cast<int32_t>(sound->voices.size());
}

void mk_audio_sound_set_volume(void* handle, float volume) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    sound->volume = volume < 0.0f ? 0.0f : volume;
    for (Sound::Voice* voice : sound->voices) {
        if (voice->soundReady) ma_sound_set_volume(&voice->sound, sound->volume);
    }
}

float mk_audio_sound_volume(void* handle) {
    const Sound* sound = static_cast<const Sound*>(handle);
    return sound != nullptr ? sound->volume : 0.0f;
}

// -1.0 is fully left, 0.0 the centre, 1.0 fully right (a non-spatial voice).
void mk_audio_sound_set_pan(void* handle, float pan) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    sound->pan = pan < -1.0f ? -1.0f : (pan > 1.0f ? 1.0f : pan);
    for (Sound::Voice* voice : sound->voices) {
        if (voice->soundReady) ma_sound_set_pan(&voice->sound, sound->pan);
    }
}

void mk_audio_sound_set_pitch(void* handle, float pitch) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    sound->pitch = pitch > 0.01f ? pitch : 0.01f;
    for (Sound::Voice* voice : sound->voices) {
        if (voice->soundReady) ma_sound_set_pitch(&voice->sound, sound->pitch);
    }
}

void mk_audio_sound_set_loop(void* handle, int32_t loop) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    sound->loop = loop != 0;
    for (Sound::Voice* voice : sound->voices) {
        if (voice->soundReady) {
            ma_sound_set_looping(&voice->sound, sound->loop ? MA_TRUE : MA_FALSE);
        }
    }
}

// Turns the 3D positioning of the clip on (1) or off (0). A spatial voice is
// placed with mk_audio_sound_set_position and heard from the listener.
void mk_audio_sound_set_spatial(void* handle, int32_t spatial) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    sound->spatial = spatial != 0;
    for (Sound::Voice* voice : sound->voices) {
        if (voice->soundReady) applyVoiceSettings(*sound, &voice->sound);
    }
}

void mk_audio_sound_set_position(void* handle, float x, float y, float z) {
    Sound* sound = static_cast<Sound*>(handle);
    if (sound == nullptr) return;
    sound->position[0] = x;
    sound->position[1] = y;
    sound->position[2] = z;
    for (Sound::Voice* voice : sound->voices) {
        if (voice->soundReady) ma_sound_set_position(&voice->sound, x, y, z);
    }
}

float mk_audio_sound_seconds(void* handle) {
    const Sound* sound = static_cast<const Sound*>(handle);
    return sound != nullptr ? static_cast<float>(sound->seconds) : 0.0f;
}

int32_t mk_audio_sound_rate(void* handle) {
    const Sound* sound = static_cast<const Sound*>(handle);
    return sound != nullptr ? static_cast<int32_t>(sound->sampleRate) : 0;
}

int32_t mk_audio_sound_channels(void* handle) {
    const Sound* sound = static_cast<const Sound*>(handle);
    return sound != nullptr ? static_cast<int32_t>(sound->channels) : 0;
}

}  // extern "C"

