// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// Android (nfsc-android): what the NDK (r27, API 28) lacks, force-included
// in the runtime's C++ on Android (runtime/CMakeLists.txt):
// - std::atomic_ref (C++20; libc++ 19, the NDK has 18): a minimal one on the
//   compiler's __atomic builtins, with wait/notify on a futex, for the
//   runtime's uses (kernel/critical_section.h, kernel/imports_unleashed.cpp,
//   game/movie_pacing.cpp). Nothing once libc++ has its own.
// - backtrace() (<execinfo.h>, bionic from API 33): the unwinder's
//   _Unwind_Backtrace below that (report/crash.cpp, report/watchdog.cpp).
#pragma once
#include <atomic>
#include <cstdint>
#include <type_traits>
#if !defined(__cpp_lib_atomic_ref)
#include <climits>
#include <linux/futex.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace std
{
    template <class T>
    class atomic_ref
    {
        static_assert(is_trivially_copyable_v<T>);
        T* m_ptr;
        static constexpr int Order(memory_order o)
        {
            switch (o)
            {
            case memory_order_relaxed: return __ATOMIC_RELAXED;
            case memory_order_consume: return __ATOMIC_CONSUME;
            case memory_order_acquire: return __ATOMIC_ACQUIRE;
            case memory_order_release: return __ATOMIC_RELEASE;
            case memory_order_acq_rel: return __ATOMIC_ACQ_REL;
            default: return __ATOMIC_SEQ_CST;
            }
        }
        static constexpr int FailOrder(memory_order o)
        {
            return o == memory_order_acq_rel ? __ATOMIC_ACQUIRE : o == memory_order_release ? __ATOMIC_RELAXED : Order(o);
        }

    public:
        using value_type = T;
        static constexpr bool is_always_lock_free = __atomic_always_lock_free(sizeof(T), 0);
        static constexpr size_t required_alignment = alignof(T);

        explicit atomic_ref(T& obj) noexcept : m_ptr(&obj) {}
        atomic_ref(const atomic_ref&) noexcept = default;
        atomic_ref& operator=(const atomic_ref&) = delete;

        T operator=(T desired) const noexcept { store(desired); return desired; }
        operator T() const noexcept { return load(); }
        bool is_lock_free() const noexcept { return __atomic_is_lock_free(sizeof(T), m_ptr); }

        void store(T desired, memory_order o = memory_order_seq_cst) const noexcept
        {
            __atomic_store(m_ptr, &desired, Order(o));
        }
        T load(memory_order o = memory_order_seq_cst) const noexcept
        {
            T v;
            __atomic_load(m_ptr, &v, Order(o));
            return v;
        }
        T exchange(T desired, memory_order o = memory_order_seq_cst) const noexcept
        {
            T old;
            __atomic_exchange(m_ptr, &desired, &old, Order(o));
            return old;
        }
        bool compare_exchange_weak(T& expected, T desired, memory_order o = memory_order_seq_cst) const noexcept
        {
            return __atomic_compare_exchange(m_ptr, &expected, &desired, true, Order(o), FailOrder(o));
        }
        bool compare_exchange_strong(T& expected, T desired, memory_order o = memory_order_seq_cst) const noexcept
        {
            return __atomic_compare_exchange(m_ptr, &expected, &desired, false, Order(o), FailOrder(o));
        }
        bool compare_exchange_weak(T& expected, T desired, memory_order s, memory_order f) const noexcept
        {
            return __atomic_compare_exchange(m_ptr, &expected, &desired, true, Order(s), Order(f));
        }
        bool compare_exchange_strong(T& expected, T desired, memory_order s, memory_order f) const noexcept
        {
            return __atomic_compare_exchange(m_ptr, &expected, &desired, false, Order(s), Order(f));
        }
        T fetch_add(T v, memory_order o = memory_order_seq_cst) const noexcept requires is_integral_v<T>
        {
            return __atomic_fetch_add(m_ptr, v, Order(o));
        }
        T fetch_sub(T v, memory_order o = memory_order_seq_cst) const noexcept requires is_integral_v<T>
        {
            return __atomic_fetch_sub(m_ptr, v, Order(o));
        }
        T fetch_and(T v, memory_order o = memory_order_seq_cst) const noexcept requires is_integral_v<T>
        {
            return __atomic_fetch_and(m_ptr, v, Order(o));
        }
        T fetch_or(T v, memory_order o = memory_order_seq_cst) const noexcept requires is_integral_v<T>
        {
            return __atomic_fetch_or(m_ptr, v, Order(o));
        }
        T fetch_xor(T v, memory_order o = memory_order_seq_cst) const noexcept requires is_integral_v<T>
        {
            return __atomic_fetch_xor(m_ptr, v, Order(o));
        }
        T operator++() const noexcept requires is_integral_v<T> { return fetch_add(1) + 1; }
        T operator--() const noexcept requires is_integral_v<T> { return fetch_sub(1) - 1; }
        T operator+=(T v) const noexcept requires is_integral_v<T> { return fetch_add(v) + v; }
        T operator-=(T v) const noexcept requires is_integral_v<T> { return fetch_sub(v) - v; }

        // A futex on the word (4-byte types), else a yielding spin.
        void wait(T old, memory_order o = memory_order_seq_cst) const noexcept
        {
            while (true)
            {
                T now = load(o);
                if (__builtin_memcmp(&now, &old, sizeof(T)) != 0)
                    return;
                if constexpr (sizeof(T) == 4)
                {
                    uint32_t raw;
                    __builtin_memcpy(&raw, &old, 4);
                    syscall(SYS_futex, reinterpret_cast<uint32_t*>(m_ptr), FUTEX_WAIT_PRIVATE, raw, nullptr, nullptr, 0);
                }
                else
                    sched_yield();
            }
        }
        void notify_one() const noexcept
        {
            if constexpr (sizeof(T) == 4)
                syscall(SYS_futex, reinterpret_cast<uint32_t*>(m_ptr), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
        }
        void notify_all() const noexcept
        {
            if constexpr (sizeof(T) == 4)
                syscall(SYS_futex, reinterpret_cast<uint32_t*>(m_ptr), FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0);
        }
    };
    template <class T>
    atomic_ref(T&) -> atomic_ref<T>;
}
#endif

#if defined(__ANDROID_API__) && __ANDROID_API__ < 33
#include <unwind.h>
namespace sb_android
{
    struct BacktraceState
    {
        void** frames;
        int max;
        int count;
    };
    inline _Unwind_Reason_Code BacktraceStep(_Unwind_Context* context, void* arg)
    {
        BacktraceState* s = static_cast<BacktraceState*>(arg);
        uintptr_t pc = _Unwind_GetIP(context);
        if (pc != 0)
        {
            if (s->count >= s->max)
                return _URC_END_OF_STACK;
            s->frames[s->count++] = reinterpret_cast<void*>(pc);
        }
        return _URC_NO_REASON;
    }
}
inline int backtrace(void** frames, int max)
{
    sb_android::BacktraceState s{frames, max, 0};
    _Unwind_Backtrace(sb_android::BacktraceStep, &s);
    return s.count;
}
#endif
