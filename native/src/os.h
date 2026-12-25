// the few things linux, macos and windows spell differently: threads, clocks, wake-ups and wiping memory.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#include <process.h>

typedef SRWLOCK            BfMutex;
typedef CONDITION_VARIABLE BfCond;
typedef HANDLE             BfThread;
#define BF_MUTEX_INIT SRWLOCK_INIT
#define BF_THREAD     unsigned __stdcall
#define BF_THREAD_END 0

static inline void bf_mutex_init(BfMutex *m) { InitializeSRWLock(m); }
static inline void bf_mutex_drop(BfMutex *m) { (void)m; }
static inline void bf_lock(BfMutex *m) { AcquireSRWLockExclusive(m); }
static inline void bf_unlock(BfMutex *m) { ReleaseSRWLockExclusive(m); }
static inline void bf_cond_init(BfCond *c) { InitializeConditionVariable(c); }
static inline void bf_cond_drop(BfCond *c) { (void)c; }
static inline void bf_wait(BfCond *c, BfMutex *m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }
static inline void bf_wake_all(BfCond *c) { WakeAllConditionVariable(c); }
static inline bool bf_thread_start(BfThread *t, unsigned(__stdcall *run)(void *), void *arg) {
    *t = (HANDLE)_beginthreadex(NULL, 0, run, arg, 0, NULL);
    return *t != NULL;
}
static inline void bf_thread_join(BfThread t) {
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}
static inline void bf_thread_detach(BfThread t) { CloseHandle(t); }
static inline int64_t bf_now_ms(void) { return (int64_t)GetTickCount64(); }
static inline void bf_sleep_ms(uint32_t ms) { Sleep(ms); }
static inline void bf_wipe(void *p, size_t len) { SecureZeroMemory(p, len); }
#define strncasecmp _strnicmp
#else
#include <pthread.h>
#include <string.h>
#include <strings.h>
#include <time.h>

typedef pthread_mutex_t BfMutex;
typedef pthread_cond_t  BfCond;
typedef pthread_t       BfThread;
#define BF_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define BF_THREAD     void *
#define BF_THREAD_END NULL

static inline void bf_mutex_init(BfMutex *m) { pthread_mutex_init(m, NULL); }
static inline void bf_mutex_drop(BfMutex *m) { pthread_mutex_destroy(m); }
static inline void bf_lock(BfMutex *m) { pthread_mutex_lock(m); }
static inline void bf_unlock(BfMutex *m) { pthread_mutex_unlock(m); }
static inline void bf_cond_init(BfCond *c) { pthread_cond_init(c, NULL); }
static inline void bf_cond_drop(BfCond *c) { pthread_cond_destroy(c); }
static inline void bf_wait(BfCond *c, BfMutex *m) { pthread_cond_wait(c, m); }
static inline void bf_wake_all(BfCond *c) { pthread_cond_broadcast(c); }
static inline bool bf_thread_start(BfThread *t, void *(*run)(void *), void *arg) { return pthread_create(t, NULL, run, arg) == 0; }
static inline void bf_thread_join(BfThread t) { pthread_join(t, NULL); }
static inline void bf_thread_detach(BfThread t) { pthread_detach(t); }
static inline int64_t bf_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static inline void bf_sleep_ms(uint32_t ms) {
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&t, NULL);
}
static inline void bf_wipe(void *p, size_t len) {
    memset(p, 0, len);
    __asm__ __volatile__("" : : "r"(p) : "memory");
}
#endif

// the system's certificate authorities as a file, for libraries that were built on another computer and
// look in the wrong place. NULL when they find them without help.
const char *bf_ca_file(void);

// wakes the ui thread, which watches bf_signal_fd. a raised signal stays up until it is cleared.
typedef enum { BF_SIGNAL_QUEUE, BF_SIGNAL_PLAYER, BF_SIGNALS } BfSignal;
int32_t bf_signal_fd(BfSignal which);
void    bf_signal_raise(BfSignal which);
void    bf_signal_clear(BfSignal which);
