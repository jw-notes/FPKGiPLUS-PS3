// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.

#pragma once
// The PS3 toolchain's libstdc++ (ps3dev, GCC 7.2) is built without gthreads:
// std::mutex, std::thread, std::condition_variable and std::this_thread do not
// exist, while std::lock_guard, std::unique_lock and std::atomic do. PSL1GHT
// does provide pthreads, so this supplies the subset FPKGi+ uses on top of
// them. It is force-included into every PS3 translation unit (Makefile.ps3,
// -include) and is never used by the host or PS4 builds.
#if defined(__cplusplus) && defined(LIB_PS3)

// PSL1GHT's pthread.h (pthreads-embedded) has no extern "C" guard of its own:
// included from C++ as is, every pthread call would link against C++-mangled
// names that do not exist. Being force-included first, this is where
// <pthread.h> is first seen in every translation unit.
extern "C" {
#include <pthread.h>
}
#include <sys/sem.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>  // lock_guard, unique_lock
#include <utility>

// Condition variables that sleep. PSL1GHT's pthread_cond_wait never does: its
// wait (pte_osSemaphoreCancellablePend) loops on a semaphore *try*-wait and a
// thread yield, so every thread waiting for work kept a hardware thread busy.
// The yield only gives way to threads of the same or a higher priority, so
// with FPKGi+'s idle workers spinning at 1001 nothing below them ran at all:
// not the system's PS button menu or quit screen, which never finished
// loading and left the console to be switched off (2026-11-18). These block
// in the kernel on an lv2 semaphore instead (sys_semaphore_wait, syscall 92,
// as PSL1GHT's mutex lock already does).
namespace ps3cv {

struct cond {
    sys_sem_t sem = 0;
    std::atomic<int> waiters{0};
    std::atomic<int> state{0};  // 0 not created, 1 being created, 2 ready
};

// Created on first use: PTHREAD_COND_INITIALIZER objects are static.
inline void ready(cond* c) {
    if (c->state.load() == 2) return;
    int expected = 0;
    if (c->state.compare_exchange_strong(expected, 1)) {
        sys_sem_attr_t attr = {};
        attr.attr_protocol = SYS_SEM_ATTR_PROTOCOL;
        attr.attr_pshared = SYS_SEM_ATTR_PSHARED;
        sysSemCreate(&c->sem, &attr, 0, 0x7FFFFFFF);
        c->state = 2;
    } else {
        while (c->state.load() != 2) usleep(100);
    }
}

inline int init(cond* c, const void*) {
    c->sem = 0;
    c->waiters = 0;
    c->state = 0;
    return 0;
}

inline int destroy(cond* c) {
    if (c->state.load() == 2) sysSemDestroy(c->sem);
    c->state = 0;
    return 0;
}

// The caller holds `m`. Counted as waiting before `m` is let go, so a signal
// sent between the unlock and the sleep is kept by the semaphore, not lost.
// Wakes can be spurious (every caller here waits in a loop on its condition).
inline int wait(cond* c, pthread_mutex_t* m) {
    ready(c);
    ++c->waiters;
    pthread_mutex_unlock(m);
    sysSemWait(c->sem, 0);  // 0: no timeout
    pthread_mutex_lock(m);
    return 0;
}

inline int signal(cond* c) {
    ready(c);
    int w = c->waiters.load();
    while (w > 0) {
        if (c->waiters.compare_exchange_weak(w, w - 1)) {
            sysSemPost(c->sem, 1);
            break;
        }
    }
    return 0;
}

inline int broadcast(cond* c) {
    ready(c);
    const int w = c->waiters.exchange(0);
    if (w > 0) sysSemPost(c->sem, w);
    return 0;
}

}  // namespace ps3cv

// Every pthread condition in the PS3 build is one of these (worker.cpp uses
// pthread_cond_* directly; this header is force-included before it).
#undef PTHREAD_COND_INITIALIZER
#define PTHREAD_COND_INITIALIZER {}
#define pthread_cond_t ps3cv::cond
#define pthread_cond_init(c, a) ps3cv::init((c), (a))
#define pthread_cond_destroy(c) ps3cv::destroy(c)
#define pthread_cond_wait(c, m) ps3cv::wait((c), (m))
#define pthread_cond_signal(c) ps3cv::signal(c)
#define pthread_cond_broadcast(c) ps3cv::broadcast(c)

namespace std {

class mutex {
public:
    mutex() { pthread_mutex_init(&m_, nullptr); }
    ~mutex() { pthread_mutex_destroy(&m_); }
    mutex(const mutex&) = delete;
    mutex& operator=(const mutex&) = delete;
    void lock() { pthread_mutex_lock(&m_); }
    void unlock() { pthread_mutex_unlock(&m_); }
    bool try_lock() { return pthread_mutex_trylock(&m_) == 0; }
    pthread_mutex_t* native_handle() { return &m_; }

private:
    pthread_mutex_t m_;
};

// The same, lockable again by the thread holding it (core/usb_ext's drive lock).
class recursive_mutex {
public:
    recursive_mutex() {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&m_, &attr);
        pthread_mutexattr_destroy(&attr);
    }
    ~recursive_mutex() { pthread_mutex_destroy(&m_); }
    recursive_mutex(const recursive_mutex&) = delete;
    recursive_mutex& operator=(const recursive_mutex&) = delete;
    void lock() { pthread_mutex_lock(&m_); }
    void unlock() { pthread_mutex_unlock(&m_); }
    bool try_lock() { return pthread_mutex_trylock(&m_) == 0; }

private:
    pthread_mutex_t m_;
};

class condition_variable {
public:
    condition_variable() { pthread_cond_init(&c_, nullptr); }
    ~condition_variable() { pthread_cond_destroy(&c_); }
    condition_variable(const condition_variable&) = delete;
    condition_variable& operator=(const condition_variable&) = delete;
    void notify_one() { pthread_cond_signal(&c_); }
    void notify_all() { pthread_cond_broadcast(&c_); }
    void wait(unique_lock<mutex>& lock) { pthread_cond_wait(&c_, lock.mutex()->native_handle()); }
    template <class Predicate>
    void wait(unique_lock<mutex>& lock, Predicate ready) {
        while (!ready()) wait(lock);
    }

private:
    pthread_cond_t c_;
};

// std::thread over pthread_create. A thread that cannot be created leaves the
// object not joinable (there are no exceptions to report it with).
class thread {
public:
    thread() = default;
    template <class F, class... Args>
    explicit thread(F&& f, Args&&... args) {
        auto* body = new std::function<void()>(std::bind(std::forward<F>(f), std::forward<Args>(args)...));
        // An explicit stack: the console's default is small, and a thread
        // that overruns it crashes the app and freezes the whole PS3.
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 512 * 1024);
        if (pthread_create(&t_, &attr, &thread::run, body) == 0) joinable_ = true;
        else delete body;
        pthread_attr_destroy(&attr);
    }
    thread(thread&& other) noexcept : t_(other.t_), joinable_(other.joinable_) { other.joinable_ = false; }
    thread& operator=(thread&& other) noexcept {
        if (this != &other) {
            t_ = other.t_;
            joinable_ = other.joinable_;
            other.joinable_ = false;
        }
        return *this;
    }
    thread(const thread&) = delete;
    thread& operator=(const thread&) = delete;
    bool joinable() const { return joinable_; }
    void join() {
        if (joinable_) pthread_join(t_, nullptr);
        joinable_ = false;
    }
    void detach() {
        if (joinable_) pthread_detach(t_);
        joinable_ = false;
    }

private:
    static void* run(void* p) {
        std::unique_ptr<std::function<void()>> body(static_cast<std::function<void()>*>(p));
        (*body)();
        return nullptr;
    }
    pthread_t t_{};
    bool joinable_ = false;
};

namespace this_thread {
template <class Rep, class Period>
void sleep_for(const chrono::duration<Rep, Period>& d) {
    const auto us = chrono::duration_cast<chrono::microseconds>(d).count();
    if (us > 0) usleep((useconds_t)us);
}
inline void yield() { usleep(0); }
}  // namespace this_thread

}  // namespace std

#endif
