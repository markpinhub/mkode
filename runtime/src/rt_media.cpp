// rt_media.cpp - MKOD runtime: WAV playback and system sounds through winmm.
#include <windows.h>
#include <mmsystem.h>

#include <cstdint>
#include <cstring>
#include <string>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

std::wstring toWide(const char* utf8) {
    if (utf8 == nullptr) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (length <= 1) return std::wstring();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
    return wide;
}

}  // namespace

extern "C" {

// Plays a WAV file asynchronously; `loop` keeps it repeating until stop.
int32_t mk_media_play(const char* path, int32_t loop) {
    if (path == nullptr || *path == '\0') return 0;
    const std::wstring wide = toWide(path);
    DWORD flags = SND_FILENAME | SND_ASYNC | SND_NODEFAULT;
    if (loop != 0) flags |= SND_LOOP;
    if (PlaySoundW(wide.c_str(), nullptr, flags) == FALSE) {
        mk_rt_set_last_error("PlaySound failed");
        return 0;
    }
    return 1;
}

void mk_media_stop() { PlaySoundW(nullptr, nullptr, 0); }

// kind: 0 = default, 1 = information, 2 = warning, 3 = error.
int32_t mk_media_beep(int32_t kind) {
    UINT type = MB_OK;
    if (kind == 1) type = MB_ICONINFORMATION;
    else if (kind == 2) type = MB_ICONWARNING;
    else if (kind == 3) type = MB_ICONERROR;
    return MessageBeep(type) != FALSE ? 1 : 0;
}

// Parses a RIFF/WAVE header and returns the clip length in milliseconds, or -1.
int64_t mk_media_wav_duration(const char* path) {
    if (path == nullptr || *path == '\0') return -1;
    const std::wstring wide = toWide(path);
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return -1;
    struct Header {
        char riff[4];
        uint32_t size;
        char wave[4];
    } header{};
    DWORD read = 0;
    if (ReadFile(file, &header, sizeof(header), &read, nullptr) == 0 || read != sizeof(header) ||
        std::memcmp(header.riff, "RIFF", 4) != 0 || std::memcmp(header.wave, "WAVE", 4) != 0) {
        CloseHandle(file);
        return -1;
    }
    uint32_t byteRate = 0;
    uint32_t dataSize = 0;
    bool haveFormat = false;
    bool haveData = false;
    while (!haveData) {
        struct Chunk {
            char id[4];
            uint32_t size;
        } chunk{};
        if (ReadFile(file, &chunk, sizeof(chunk), &read, nullptr) == 0 ||
            read != sizeof(chunk)) {
            break;
        }
        if (std::memcmp(chunk.id, "fmt ", 4) == 0) {
            struct Format {
                uint16_t audioFormat;
                uint16_t channels;
                uint32_t sampleRate;
                uint32_t rate;
                uint16_t blockAlign;
                uint16_t bits;
            } format{};
            const DWORD want = chunk.size < sizeof(format) ? chunk.size : sizeof(format);
            if (ReadFile(file, &format, want, &read, nullptr) == 0 || read != want) break;
            byteRate = format.rate;
            haveFormat = byteRate > 0;
            if (chunk.size > want) {
                SetFilePointer(file, static_cast<LONG>(chunk.size - want), nullptr,
                               FILE_CURRENT);
            }
        } else if (std::memcmp(chunk.id, "data", 4) == 0) {
            dataSize = chunk.size;
            haveData = true;
        } else {
            SetFilePointer(file, static_cast<LONG>(chunk.size + (chunk.size & 1u)), nullptr,
                           FILE_CURRENT);
        }
    }
    CloseHandle(file);
    if (!haveFormat || !haveData || byteRate == 0) return -1;
    return static_cast<int64_t>(dataSize) * 1000 / static_cast<int64_t>(byteRate);
}

}  // extern "C"