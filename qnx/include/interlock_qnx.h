/*
 * interlock_qnx.h - small QNX helpers shared by the Interlock processes.
 * QNX-only.
 */
#ifndef INTERLOCK_QNX_H
#define INTERLOCK_QNX_H

#include <stdint.h>
#include <time.h>

/* Run the calling thread at a SCHED_FIFO priority. Returns 0 or an errno. */
int interlock_set_fifo_priority(int prio);

/* Lock all current and future memory of the process into RAM (mlockall), so
 * no page fault can delay a safety decision. Returns 0 or an errno. */
int interlock_lock_memory(void);

/* CLOCK_MONOTONIC in microseconds (the time base for freshness checks). */
uint64_t interlock_now_us(void);

/* System-wide monotonic milliseconds (since boot) for logs that can be
 * compared across processes. */
double interlock_uptime_ms(void);

/* Convert a ClockCycles() delta to nanoseconds / seconds. */
uint64_t interlock_cycles_to_ns(uint64_t cycles);
double   interlock_cycles_to_s(uint64_t cycles);

/*
 * Create a periodic timer that delivers a pulse (code, priority) to the channel
 * chid of the calling process every period_ns. Returns 0 or -1 (errno set).
 * Using pulses keeps the periodic work inside the same MsgReceive() loop as all
 * other messages: no signal handlers, no extra threads.
 */
int interlock_start_periodic_pulse(int chid, int prio, int code, uint32_t period_ns,
                                   timer_t *out_timer);

#endif
