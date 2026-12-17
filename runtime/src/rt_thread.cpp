// rt_thread.cpp - MKOD runtime: threads, mutexes, condition variables and
// atomics (MarkK 1.0).
//
// The handles are small C++ objects allocated with new/delete; the C ABI only
// sees them as `void*`.
#include <windows.h>

#include <cstdint>

namespace {

using ThreadEntry = int32_t (*)(void*);

struct ThreadHandle {
    HANDLE thread = nullptr;
    ThreadEntry entry = nullptr;
    void* argument = nullptr;
    int32_t result = 0;
    bool joined = false;
};

struct MutexHandle {
    SRWLOCK lock = SRWLOCK_INIT;
};

struct CondHandle {
    CONDITION_VARIABLE variable = CONDITION_VARIABLE_INIT;
};

struct AtomicHandle {
    volatile LONG64 value = 0;
};

DWORD WINAPI threadStart(void* raw) {
    ThreadHandle* handle = static_cast<ThreadHandle*>(raw);
    handle->result = handle->entry != nullptr ? handle->entry(handle->argument) : 0;
    return 0;
}

}  // namespace

extern "C" {

void* mk_thread_spawn(int32_t (*entry)(void*), void* argument) {
    auto* handle = new ThreadHandle();
    handle->entry = entry;
    handle->argument = argument;
    handle->thread = CreateThread(nullptr, 0, threadStart, handle, 0, nullptr);
    if (handle->thread == nullptr) {
        delete handle;
        return nullptr;
    }
    return handle;
}

int32_t mk_thread_join(void* raw) {
    auto* handle = static_cast<ThreadHandle*>(raw);
    if (handle == nullptr) return -1;
    if (!handle->joined) {
        WaitForSingleObject(handle->thread, INFINITE);
        handle->joined = true;
    }
    const int32_t result = handle->result;
    CloseHandle(handle->thread);
    delete handle;
    return result;
}

void mk_thread_detach(void* raw) {
    auto* handle = static_cast<ThreadHandle*>(raw);
    if (handle == nullptr) return;
    CloseHandle(handle->thread);
    delete handle;
}

int64_t mk_thread_current_id() { return static_cast<int64_t>(GetCurrentThreadId()); }

int32_t mk_thread_available() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return static_cast<int32_t>(info.dwNumberOfProcessors);
}

void mk_thread_yield() { SwitchToThread(); }

void mk_thread_sleep_ms(int32_t milliseconds) {
    if (milliseconds <= 0) {
        SwitchToThread();
        return;
    }
    Sleep(static_cast<DWORD>(milliseconds));
}

void* mk_mutex_new() { return new MutexHandle(); }

int32_t mk_mutex_lock(void* raw) {
    auto* handle = static_cast<MutexHandle*>(raw);
    if (handle == nullptr) return 0;
    AcquireSRWLockExclusive(&handle->lock);
    return 1;
}

int32_t mk_mutex_try_lock(void* raw) {
    auto* handle = static_cast<MutexHandle*>(raw);
    if (handle == nullptr) return 0;
    return TryAcquireSRWLockExclusive(&handle->lock) ? 1 : 0;
}

void mk_mutex_unlock(void* raw) {
    auto* handle = static_cast<MutexHandle*>(raw);
    if (handle == nullptr) return;
    ReleaseSRWLockExclusive(&handle->lock);
}

void mk_mutex_free(void* raw) { delete static_cast<MutexHandle*>(raw); }

void* mk_cond_new() { return new CondHandle(); }

int32_t mk_cond_wait(void* rawCond, void* rawMutex) {
    auto* cond = static_cast<CondHandle*>(rawCond);
    auto* mutex = static_cast<MutexHandle*>(rawMutex);
    if (cond == nullptr || mutex == nullptr) return 0;
    SleepConditionVariableSRW(&cond->variable, &mutex->lock, INFINITE, 0);
    return 1;
}

int32_t mk_cond_wait_ms(void* rawCond, void* rawMutex, int32_t milliseconds) {
    auto* cond = static_cast<CondHandle*>(rawCond);
    auto* mutex = static_cast<MutexHandle*>(rawMutex);
    if (cond == nullptr || mutex == nullptr) return 0;
    const BOOL ok = SleepConditionVariableSRW(&cond->variable, &mutex->lock,
                                              static_cast<DWORD>(milliseconds < 0 ? 0 : milliseconds),
                                              0);
    return ok ? 1 : 0;
}

void mk_cond_signal(void* rawCond) {
    auto* cond = static_cast<CondHandle*>(rawCond);
    if (cond == nullptr) return;
    WakeConditionVariable(&cond->variable);
}

void mk_cond_broadcast(void* rawCond) {
    auto* cond = static_cast<CondHandle*>(rawCond);
    if (cond == nullptr) return;
    WakeAllConditionVariable(&cond->variable);
}

void mk_cond_free(void* rawCond) { delete static_cast<CondHandle*>(rawCond); }

void* mk_atomic_new(int64_t initial) {
    auto* handle = new AtomicHandle();
    handle->value = static_cast<LONG64>(initial);
    return handle;
}

int64_t mk_atomic_add(void* raw, int64_t delta) {
    auto* handle = static_cast<AtomicHandle*>(raw);
    if (handle == nullptr) return 0;
    return static_cast<int64_t>(InterlockedAdd64(&handle->value, static_cast<LONG64>(delta)));
}

int64_t mk_atomic_load(void* raw) {
    auto* handle = static_cast<AtomicHandle*>(raw);
    if (handle == nullptr) return 0;
    return static_cast<int64_t>(InterlockedCompareExchange64(&handle->value, 0, 0));
}

void mk_atomic_store(void* raw, int64_t value) {
    auto* handle = static_cast<AtomicHandle*>(raw);
    if (handle == nullptr) return;
    InterlockedExchange64(&handle->value, static_cast<LONG64>(value));
}

int32_t mk_atomic_cas(void* raw, int64_t expected, int64_t value) {
    auto* handle = static_cast<AtomicHandle*>(raw);
    if (handle == nullptr) return 0;
    return InterlockedCompareExchange64(&handle->value, static_cast<LONG64>(value),
                                        static_cast<LONG64>(expected)) ==
                   static_cast<LONG64>(expected)
               ? 1
               : 0;
}

void mk_atomic_free(void* raw) { delete static_cast<AtomicHandle*>(raw); }

}  // extern "C"