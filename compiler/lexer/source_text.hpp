// source_text.hpp - decodes MKOD source files to UTF-8 (MarkK 1.0)
//
// MKOD sources are UTF-8, but editors on Windows also save files as UTF-8 with
// a BOM, UTF-16 (little or big endian) or the system ANSI code page
// (Windows-1251 on Russian Windows). decodeSourceText() normalises all of
// these to UTF-8 so the lexer and the C++ back-end (cl.exe /utf-8) always see
// valid UTF-8 bytes, whatever encoding the editor picked.
#pragma once

#include <windows.h>

#include <string>

namespace mkod {

inline bool isValidUtf8(const std::string& text) {
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(text.data());
    const size_t size = text.size();
    size_t i = 0;
    while (i < size) {
        const unsigned char c = bytes[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        size_t extra = 0;
        unsigned int cp = 0;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + extra >= size) return false;
        for (size_t k = 1; k <= extra; ++k) {
            const unsigned char cc = bytes[i + k];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (extra == 1 && cp < 0x80) return false;
        if (extra == 2 && cp < 0x800) return false;
        if (extra == 3 && cp < 0x10000) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += extra + 1;
    }
    return true;
}

inline std::string wideToUtf8(const wchar_t* data, int length) {
    if (length <= 0) return std::string();
    const int size = WideCharToMultiByte(CP_UTF8, 0, data, length, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return std::string();
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, data, length, out.data(), size, nullptr, nullptr);
    return out;
}

inline std::string utf16ToUtf8(const std::string& raw, bool bigEndian) {
    const size_t offset = 2;  // BOM
    if (raw.size() <= offset) return std::string();
    const size_t units = (raw.size() - offset) / 2;
    std::wstring wide(units, L'\0');
    for (size_t i = 0; i < units; ++i) {
        const unsigned char first = static_cast<unsigned char>(raw[offset + i * 2]);
        const unsigned char second = static_cast<unsigned char>(raw[offset + i * 2 + 1]);
        const unsigned int value = bigEndian
                                       ? (static_cast<unsigned int>(first) << 8) | second
                                       : (static_cast<unsigned int>(second) << 8) | first;
        wide[i] = static_cast<wchar_t>(value);
    }
    return wideToUtf8(wide.data(), static_cast<int>(wide.size()));
}

// Detects BOM-less UTF-16: for mostly ASCII source every other byte is NUL.
inline bool looksLikeUtf16(const std::string& raw, bool& bigEndian) {
    if (raw.size() < 4 || raw.size() % 2 != 0) return false;
    size_t evenZero = 0;
    size_t oddZero = 0;
    const size_t pairs = raw.size() / 2;
    for (size_t i = 0; i < pairs; ++i) {
        if (raw[i * 2] == '\0') ++evenZero;
        if (raw[i * 2 + 1] == '\0') ++oddZero;
    }
    if (oddZero * 4 >= pairs * 3 && evenZero * 10 <= pairs) {
        bigEndian = false;
        return true;
    }
    if (evenZero * 4 >= pairs * 3 && oddZero * 10 <= pairs) {
        bigEndian = true;
        return true;
    }
    return false;
}

inline std::string decodeSourceText(const std::string& raw) {
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        return raw.substr(3);
    }
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF &&
        static_cast<unsigned char>(raw[1]) == 0xFE) {
        return utf16ToUtf8(raw, false);
    }
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFE &&
        static_cast<unsigned char>(raw[1]) == 0xFF) {
        return utf16ToUtf8(raw, true);
    }
    bool bigEndian = false;
    if (looksLikeUtf16(raw, bigEndian)) {
        std::string withBom;
        withBom.reserve(raw.size() + 2);
        withBom.push_back(static_cast<char>(bigEndian ? 0xFE : 0xFF));
        withBom.push_back(static_cast<char>(bigEndian ? 0xFF : 0xFE));
        withBom += raw;
        return utf16ToUtf8(withBom, bigEndian);
    }
    if (isValidUtf8(raw)) return raw;
    // Not UTF-8: treat the bytes as the Windows ANSI code page (Windows-1251
    // on Russian systems), which is what "ANSI"/"Windows" encoding means in
    // Visual Studio, Notepad and the VS Code encoding picker.
    const int wideLength =
        MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wideLength <= 0) return raw;
    std::wstring wide(static_cast<size_t>(wideLength), L'\0');
    MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), wide.data(),
                        wideLength);
    return wideToUtf8(wide.data(), wideLength);
}

}  // namespace mkod
