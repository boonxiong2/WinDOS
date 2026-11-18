/* pid.h — simple PID allocator */
#pragma once
#include "../boot/types.h"

typedef u32 pid_t;

static pid_t _next_pid = 1;

static inline pid_t pid_alloc() { return _next_pid++; }
/* 注意：这不是"当前进程"——只是最后分配到的号。
   真正的当前进程请用 sched_current_pid()（desk/sched.h）。 */
static inline pid_t pid_last_alloc() { return _next_pid - 1; }
