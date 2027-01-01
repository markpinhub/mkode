// rt_time.cpp - MKOD runtime: clocks, sleeping and calendar conversion.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

namespace {

int64_t fileTimeToUnixMs(const FILETIME& ft) {
    ULARGE_INTEGER value;
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    // 100ns intervals since 1601-01-01 -> ms since 1970-01-01.
    return static_cast<int64_t>(value.QuadPart / 10000ull) - 11644473600000ll;
}

int64_t nowUnixMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return fileTimeToUnixMs(ft);
}

std::tm localTm(int64_t unixMs) {
    const std::time_t seconds = static_cast<std::time_t>(unixMs / 1000);
    std::tm out{};
    localtime_s(&out, &seconds);
    return out;
}

std::tm utcTm(int64_t unixMs) {
    const std::time_t seconds = static_cast<std::time_t>(unixMs / 1000);
    std::tm out{};
    gmtime_s(&out, &seconds);
    return out;
}

}  // namespace

extern "C" {

int64_t mk_time_unix_ms() { return nowUnixMs(); }

int64_t mk_time_unix_s() { return nowUnixMs() / 1000; }

int64_t mk_time_ticks_us() {
    static const int64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<int64_t>(f.QuadPart);
    }();
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return static_cast<int64_t>((counter.QuadPart * 1000000ll) / frequency);
}

int64_t mk_time_ticks_ms() { return mk_time_ticks_us() / 1000; }

void mk_time_sleep_ms(int32_t milliseconds) {
    if (milliseconds <= 0) {
        SwitchToThread();
        return;
    }
    Sleep(static_cast<DWORD>(milliseconds));
}

int32_t mk_time_year(int64_t unixMs) { return localTm(unixMs).tm_year + 1900; }
int32_t mk_time_month(int64_t unixMs) { return localTm(unixMs).tm_mon + 1; }
int32_t mk_time_day(int64_t unixMs) { return localTm(unixMs).tm_mday; }
int32_t mk_time_hour(int64_t unixMs) { return localTm(unixMs).tm_hour; }
int32_t mk_time_minute(int64_t unixMs) { return localTm(unixMs).tm_min; }
int32_t mk_time_second(int64_t unixMs) { return localTm(unixMs).tm_sec; }
int32_t mk_time_millisecond(int64_t unixMs) {
    return static_cast<int32_t>(((unixMs % 1000) + 1000) % 1000);
}
int32_t mk_time_weekday(int64_t unixMs) { return localTm(unixMs).tm_wday; }
int32_t mk_time_day_of_year(int64_t unixMs) { return localTm(unixMs).tm_yday + 1; }

int64_t mk_time_make(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute,
                     int32_t second) {
    std::tm value{};
    value.tm_year = year - 1900;
    value.tm_mon = month - 1;
    value.tm_mday = day;
    value.tm_hour = hour;
    value.tm_min = minute;
    value.tm_sec = second;
    value.tm_isdst = -1;
    return static_cast<int64_t>(std::mktime(&value)) * 1000;
}

// UTC calendar accessors used by std.datetime. `mk_time_*` above are local.
int32_t mk_time_utc_year(int64_t unixMs) { return utcTm(unixMs).tm_year + 1900; }
int32_t mk_time_utc_month(int64_t unixMs) { return utcTm(unixMs).tm_mon + 1; }
int32_t mk_time_utc_day(int64_t unixMs) { return utcTm(unixMs).tm_mday; }
int32_t mk_time_utc_hour(int64_t unixMs) { return utcTm(unixMs).tm_hour; }
int32_t mk_time_utc_minute(int64_t unixMs) { return utcTm(unixMs).tm_min; }
int32_t mk_time_utc_second(int64_t unixMs) { return utcTm(unixMs).tm_sec; }
int32_t mk_time_utc_weekday(int64_t unixMs) { return utcTm(unixMs).tm_wday; }
int32_t mk_time_utc_day_of_year(int64_t unixMs) { return utcTm(unixMs).tm_yday + 1; }

int64_t mk_time_make_utc(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute,
                         int32_t second, int32_t millisecond) {
    std::tm value{};
    value.tm_year = year - 1900;
    value.tm_mon = month - 1;
    value.tm_mday = day;
    value.tm_hour = hour;
    value.tm_min = minute;
    value.tm_sec = second;
    value.tm_isdst = 0;
    const std::time_t seconds = _mkgmtime(&value);
    if (seconds == static_cast<std::time_t>(-1)) return -1;
    return static_cast<int64_t>(seconds) * 1000 + millisecond;
}

void mk_time_format(int64_t unixMs, const char* format, void* out) {
    if (out == nullptr) return;
    const std::tm value = localTm(unixMs);
    char buffer[512];
    const char* pattern = format == nullptr || *format == '\0' ? "%Y-%m-%d %H:%M:%S" : format;
    const size_t written = std::strftime(buffer, sizeof(buffer), pattern, &value);
    *static_cast<std::string*>(out) = std::string(buffer, written);
}

void mk_time_format_iso(int64_t unixMs, void* out) {
    if (out == nullptr) return;
    const std::tm value = utcTm(unixMs);
    char buffer[64];
    const size_t millis = static_cast<size_t>(((unixMs % 1000) + 1000) % 1000);
    const size_t written = std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &value);
    char suffix[8];
    std::snprintf(suffix, sizeof(suffix), ".%03zuZ", millis);
    *static_cast<std::string*>(out) = std::string(buffer, written) + suffix;
}

int64_t mk_time_file_time_ms(const char* path);

}  // extern "C"