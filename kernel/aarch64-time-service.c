#ifdef __linux__
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <time.h>

#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

#include "fs/fd.h"
#include "guest/aarch64/linux-signal-abi.h"
#include "guest/aarch64/linux-time-abi.h"
#include "guest/memory/address-space.h"
#include "kernel/aarch64-time-service.h"
#include "kernel/errno.h"
#include "kernel/resource.h"
#include "kernel/task.h"
#include "kernel/timerfd.h"
#include "util/timer.h"

#define AARCH64_TIME_USER_ADDRESS_LIMIT \
    (AARCH64_LINUX_USER_ADDRESS_MAX + UINT64_C(1))
#define AARCH64_LINUX_KTIME_MAX_SEC INT64_C(9223372036)
#define AARCH64_LINUX_KTIME_MAX_NSEC INT64_C(854775807)

_Static_assert(AARCH64_LINUX_KTIME_MAX_SEC * INT64_C(1000000000) +
        AARCH64_LINUX_KTIME_MAX_NSEC == INT64_MAX,
        "AArch64 nanosleep 的截止上限必须匹配 Linux KTIME_MAX");

static qword_t time_result(sqword_t result) {
    return (qword_t) result;
}

static bool time_user_range_fits(qword_t address, qword_t size) {
    return address <= AARCH64_TIME_USER_ADDRESS_LIMIT &&
            size <= AARCH64_TIME_USER_ADDRESS_LIMIT - address;
}

static qword_t time_user_range_error(
        struct guest_linux_user_fault *fault, qword_t address,
        enum guest_memory_access access) {
    *fault = (struct guest_linux_user_fault) {
        .address = address,
        .access = (dword_t) access,
        .kind = GUEST_MEMORY_FAULT_ADDRESS_SIZE,
    };
    return time_result(_EFAULT);
}

static qword_t read_guest_timespec(
        const struct guest_linux_syscall_context *context,
        qword_t address, struct aarch64_linux_timespec *time,
        struct guest_linux_user_fault *fault) {
    if (!time_user_range_fits(address, sizeof(*time)))
        return time_user_range_error(
                fault, address, GUEST_MEMORY_READ);
    assert(context->user.read != NULL);
    if (!context->user.read(context->user.opaque,
            address, time, sizeof(*time), fault))
        return time_result(_EFAULT);
    return 0;
}

static qword_t write_guest_timespec(
        const struct guest_linux_syscall_context *context,
        qword_t address, struct timer_time time,
        struct guest_linux_user_fault *fault) {
    if (!time_user_range_fits(
            address, sizeof(struct aarch64_linux_timespec)))
        return time_user_range_error(
                fault, address, GUEST_MEMORY_WRITE);
    const struct aarch64_linux_timespec wire = {
        .sec = time.sec,
        .nsec = time.nsec,
    };
    assert(context->user.write != NULL);
    if (!context->user.write(context->user.opaque,
            address, &wire, sizeof(wire), fault))
        return time_result(_EFAULT);
    return 0;
}

static qword_t read_guest_itimerspec(
        const struct guest_linux_syscall_context *context,
        qword_t address, struct timer_spec *spec,
        struct guest_linux_user_fault *fault) {
    struct aarch64_linux_timespec interval;
    qword_t result = read_guest_timespec(context,
            address + __builtin_offsetof(
                    struct aarch64_linux_itimerspec, interval),
            &interval, fault);
    if ((sqword_t) result < 0)
        return result;

    struct aarch64_linux_timespec value;
    result = read_guest_timespec(context,
            address + __builtin_offsetof(
                    struct aarch64_linux_itimerspec, value),
            &value, fault);
    if ((sqword_t) result < 0)
        return result;

    *spec = (struct timer_spec) {
        .interval = {interval.sec, interval.nsec},
        .value = {value.sec, value.nsec},
    };
    return 0;
}

static qword_t write_guest_itimerspec(
        const struct guest_linux_syscall_context *context,
        qword_t address, const struct timer_spec *spec,
        struct guest_linux_user_fault *fault) {
    qword_t result = write_guest_timespec(context,
            address + __builtin_offsetof(
                    struct aarch64_linux_itimerspec, interval),
            spec->interval, fault);
    if ((sqword_t) result < 0)
        return result;
    return write_guest_timespec(context,
            address + __builtin_offsetof(
                    struct aarch64_linux_itimerspec, value),
            spec->value, fault);
}

static int_t time_syscall_int(qword_t argument) {
    return (int_t) (sdword_t) (dword_t) argument;
}

static qword_t write_guest_itimerval(
        const struct guest_linux_syscall_context *context,
        qword_t address, const struct timer_spec *spec,
        struct guest_linux_user_fault *fault) {
    const struct aarch64_linux_itimerval wire = {
        .interval = {spec->interval.sec, spec->interval.nsec / 1000},
        .value = {spec->value.sec, spec->value.nsec / 1000},
    };
    if (!time_user_range_fits(address, sizeof(wire)))
        return time_user_range_error(fault, address, GUEST_MEMORY_WRITE);
    if (!context->user.write(context->user.opaque,
            address, &wire, sizeof(wire), fault))
        return time_result(_EFAULT);
    return 0;
}

static bool valid_itimer_timeval(struct aarch64_linux_timeval value) {
    return value.sec >= 0 && value.usec >= 0 && value.usec < 1000000;
}

static struct timer_time itimer_timeval_to_time(
        struct aarch64_linux_timeval value) {
    // Linux 的 timespec64_to_ktime 将过大的正秒数饱和到 KTIME_MAX。
    if (value.sec >= AARCH64_LINUX_KTIME_MAX_SEC)
        return (struct timer_time) {
            AARCH64_LINUX_KTIME_MAX_SEC, AARCH64_LINUX_KTIME_MAX_NSEC,
        };
    return (struct timer_time) {value.sec, value.usec * 1000};
}

qword_t aarch64_linux_dispatch_setitimer(
        const struct guest_linux_syscall_context *context,
        const struct guest_linux_syscall *syscall,
        struct task *task, struct guest_linux_user_fault *fault) {
    struct aarch64_linux_itimerval wire = {0};
    qword_t address = syscall->arguments[1];
    // Linux 将 NULL new_value 视为停用；必须先完成 copyin 再校验 which。
    if (address != 0) {
        if (!time_user_range_fits(address, sizeof(wire)))
            return time_user_range_error(fault, address, GUEST_MEMORY_READ);
        if (!context->user.read(context->user.opaque,
                address, &wire, sizeof(wire), fault))
            return time_result(_EFAULT);
    }
    if (!valid_itimer_timeval(wire.interval) ||
            !valid_itimer_timeval(wire.value))
        return time_result(_EINVAL);
    struct timer_spec spec = {
        .interval = itimer_timeval_to_time(wire.interval),
        .value = itimer_timeval_to_time(wire.value),
    };
    struct timer_spec old_spec;
    int_t error = tgroup_itimer_set(task->group,
            time_syscall_int(syscall->arguments[0]), spec, &old_spec);
    if (error < 0)
        return time_result(error);
    // old_value 写回失败不撤销已经生效的定时器，保持 Linux 的副作用顺序。
    if (syscall->arguments[2] == 0)
        return 0;
    return write_guest_itimerval(context,
            syscall->arguments[2], &old_spec, fault);
}

qword_t aarch64_linux_dispatch_getitimer(
        const struct guest_linux_syscall_context *context,
        const struct guest_linux_syscall *syscall,
        struct task *task, struct guest_linux_user_fault *fault) {
    struct timer_spec spec;
    int_t error = tgroup_itimer_get(task->group,
            time_syscall_int(syscall->arguments[0]), &spec);
    if (error < 0)
        return time_result(error);
    return write_guest_itimerval(context, syscall->arguments[1], &spec, fault);
}

qword_t aarch64_linux_dispatch_timerfd_create(
        const struct guest_linux_syscall *syscall, struct task *task) {
    return time_result(timerfd_create_task(task,
            time_syscall_int(syscall->arguments[0]),
            time_syscall_int(syscall->arguments[1])));
}

qword_t aarch64_linux_dispatch_timerfd_settime(
        const struct guest_linux_syscall_context *context,
        const struct guest_linux_syscall *syscall,
        struct task *task, struct guest_linux_user_fault *fault) {
    struct timer_spec new_value;
    qword_t result = read_guest_itimerspec(context,
            syscall->arguments[2], &new_value, fault);
    if ((sqword_t) result < 0)
        return result;

    struct timer_spec old_value;
    int_t error = timerfd_settime_task(task,
            (fd_t) time_syscall_int(syscall->arguments[0]),
            time_syscall_int(syscall->arguments[1]),
            &new_value, &old_value);
    if (error < 0)
        return time_result(error);
    if (syscall->arguments[3] == 0)
        return 0;
    return write_guest_itimerspec(context,
            syscall->arguments[3], &old_value, fault);
}

qword_t aarch64_linux_dispatch_timerfd_gettime(
        const struct guest_linux_syscall_context *context,
        const struct guest_linux_syscall *syscall,
        struct task *task, struct guest_linux_user_fault *fault) {
    struct timer_spec value;
    int_t error = timerfd_gettime_task(task,
            (fd_t) time_syscall_int(syscall->arguments[0]), &value);
    if (error < 0)
        return time_result(error);
    return write_guest_itimerspec(context,
            syscall->arguments[1], &value, fault);
}

static struct timer_time cpu_time_now(void) {
    struct rusage_ usage = rusage_get_current();
    uint64_t microseconds = (uint64_t) usage.utime.usec + usage.stime.usec;
    return (struct timer_time) {
        .sec = (int64_t) usage.utime.sec + usage.stime.sec +
                (int64_t) (microseconds / UINT64_C(1000000)),
        .nsec = (int64_t) (microseconds % UINT64_C(1000000)) *
                INT64_C(1000),
    };
}

static int boottime_now(struct timer_time *time) {
#ifdef __APPLE__
    mach_timebase_info_data_t timebase;
    if (mach_timebase_info(&timebase) != KERN_SUCCESS)
        return _EINVAL;

    // 拆分商与余数，避免 arm64_32 链接 128 位除法运行库。
    uint64_t ticks = mach_continuous_time();
    uint64_t tick_quotient = ticks / timebase.denom;
    uint64_t fractional_nanoseconds = ticks % timebase.denom *
            timebase.numer / timebase.denom;
    uint64_t scaled_remainder = tick_quotient %
            UINT64_C(1000000000) * timebase.numer;
    uint64_t seconds;
    if (__builtin_mul_overflow(
                tick_quotient / UINT64_C(1000000000),
                timebase.numer, &seconds))
        return _EOVERFLOW;
    uint64_t nanoseconds = scaled_remainder % UINT64_C(1000000000) +
            fractional_nanoseconds;
    uint64_t carry = scaled_remainder / UINT64_C(1000000000) +
            nanoseconds / UINT64_C(1000000000);
    if (seconds > INT64_MAX || carry > (uint64_t) INT64_MAX - seconds)
        return _EOVERFLOW;
    seconds += carry;
    nanoseconds %= UINT64_C(1000000000);
    *time = (struct timer_time) {
        .sec = (int64_t) seconds,
        .nsec = (int64_t) nanoseconds,
    };
    return 0;
#else
    struct timespec value;
    if (clock_gettime(CLOCK_BOOTTIME, &value) < 0)
        return errno_map();
    *time = timer_time_from_timespec(value);
    return 0;
#endif
}

static int query_clock(sdword_t clock, bool resolution, struct timer_time *time) {
    clockid_t host_clock;
    switch (clock) {
        case CLOCK_REALTIME_:
        case CLOCK_REALTIME_COARSE_:
        case CLOCK_REALTIME_ALARM_:
            host_clock = CLOCK_REALTIME;
            break;
        case CLOCK_MONOTONIC_:
        case CLOCK_MONOTONIC_COARSE_:
            host_clock = CLOCK_MONOTONIC;
            break;
        case CLOCK_MONOTONIC_RAW_:
            host_clock = CLOCK_MONOTONIC_RAW;
            break;
        case CLOCK_PROCESS_CPUTIME_ID_:
        case CLOCK_THREAD_CPUTIME_ID_:
            // rusage 的用户态和内核态累计值均以微秒计。
            *time = resolution ? (struct timer_time) {.nsec = 1000} : cpu_time_now();
            return 0;
        case CLOCK_BOOTTIME_:
        case CLOCK_BOOTTIME_ALARM_:
            if (!resolution)
                return boottime_now(time);
#ifdef __APPLE__
            // mach_continuous_time 与 RAW 时钟使用同一硬件时基。
            host_clock = CLOCK_MONOTONIC_RAW;
#else
            host_clock = CLOCK_BOOTTIME;
#endif
            break;
        default:
            return _EINVAL;
    }

    struct timespec value;
    int status = resolution ? clock_getres(host_clock, &value) :
            clock_gettime(host_clock, &value);
    if (status < 0)
        return errno_map();
    *time = timer_time_from_timespec(value);
    return 0;
}

qword_t aarch64_linux_dispatch_clock_query(
        const struct guest_linux_syscall_context *context,
        const struct guest_linux_syscall *syscall,
        struct guest_linux_user_fault *fault, bool resolution) {
    struct timer_time time;
    int error = query_clock(time_syscall_int(syscall->arguments[0]), resolution, &time);
    if (error < 0)
        return time_result(error);
    if (resolution && syscall->arguments[1] == 0)
        return 0;
    return write_guest_timespec(
            context, syscall->arguments[1], time, fault);
}

static struct timer_time monotonic_now(void) {
    return timer_time_from_timespec(timespec_now(CLOCK_MONOTONIC));
}

static bool time_after(
        struct timer_time time, struct timer_time other) {
    return time.sec > other.sec ||
            (time.sec == other.sec && time.nsec > other.nsec);
}

static struct timer_time make_deadline(
        struct timer_time started, struct timer_time duration) {
    const struct timer_time maximum = {
        AARCH64_LINUX_KTIME_MAX_SEC,
        AARCH64_LINUX_KTIME_MAX_NSEC,
    };
    // Linux 先把相对时长转换为 ktime，再把绝对截止点饱和到 KTIME_MAX。
    if (duration.sec >= AARCH64_LINUX_KTIME_MAX_SEC)
        return maximum;
    struct timer_time available = timer_time_subtract(maximum, started);
    return !timer_time_positive(available) || time_after(duration, available) ?
            maximum : timer_time_add(started, duration);
}

static struct timer_time deadline_remaining(struct timer_time deadline) {
    struct timer_time remaining = timer_time_subtract(
            deadline, monotonic_now());
    return timer_time_positive(remaining) ? remaining :
            (struct timer_time) {0};
}

static struct timespec host_wait_slice(struct timer_time remaining) {
    int64_t seconds = remaining.sec;
    long nanoseconds = (long) remaining.nsec;
    // watchOS arm64_32 的 time_t 只有 32 位，长等待必须分段。
    if (seconds > INT32_MAX) {
        seconds = INT32_MAX;
        nanoseconds = 0;
    }
    return (struct timespec) {
        .tv_sec = (time_t) seconds,
        .tv_nsec = nanoseconds,
    };
}

qword_t aarch64_linux_dispatch_nanosleep(
        const struct guest_linux_syscall_context *context,
        const struct guest_linux_syscall *syscall,
        struct task *task, struct guest_linux_user_fault *fault) {
    assert(task != NULL && task == current && task->sighand != NULL);
    struct aarch64_linux_timespec request;
    qword_t copied = read_guest_timespec(
            context, syscall->arguments[0], &request, fault);
    if ((sqword_t) copied < 0)
        return copied;
    if (request.sec < 0 || request.nsec < 0 ||
            request.nsec >= INT64_C(1000000000))
        return time_result(_EINVAL);

    struct timer_time duration = {request.sec, request.nsec};
    if (timer_time_is_zero(duration))
        return 0;
    struct timer_time deadline = make_deadline(monotonic_now(), duration);

    bool interrupted = false;
    struct sighand *sighand = task->sighand;
    lock(&sighand->lock);
    while (true) {
        struct timer_time remaining = deadline_remaining(deadline);
        if (!timer_time_positive(remaining))
            break;
        struct timespec wait = host_wait_slice(remaining);
        if (wait_for(&task->pause, &sighand->lock, &wait) == _EINTR) {
            interrupted = true;
            break;
        }
    }
    unlock(&sighand->lock);
    if (!interrupted)
        return 0;

    struct timer_time remaining = deadline_remaining(deadline);
    // 到期与信号竞争时由已经完成的睡眠胜出，不写 rem。
    if (!timer_time_positive(remaining))
        return 0;

    qword_t rem_address = syscall->arguments[1];
    if (rem_address != 0) {
        qword_t written = write_guest_timespec(context,
                rem_address, remaining, fault);
        if ((sqword_t) written < 0)
            return written;
    }
    return time_result(_EINTR);
}
