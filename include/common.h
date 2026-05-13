/*
 * common.h — Shared definitions across all modules
 * ==================================================
 *
 * PURPOSE:
 * Centralizes constants, types, and extern declarations that multiple
 * modules need. This avoids circular includes and keeps magic numbers
 * out of .c files.
 *
 * DESIGN RULE:
 * Only put things here that are truly cross-cutting. Module-internal
 * constants belong in the module's own header.
 */

#ifndef COMMON_H
#define COMMON_H

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

/* -----------------------------------------------------------------------
 * Thread Stack Sizes
 * -----------------------------------------------------------------------
 * Stack sizing is one of the most critical decisions in RTOS design.
 *
 * TOO SMALL: silent stack overflow corrupts adjacent memory — the most
 *   insidious class of embedded bug. Symptoms appear far from the cause.
 *
 * TOO LARGE: wastes precious SRAM. On an nRF52840 (256 KB RAM), every
 *   extra KB matters when you have many threads.
 *
 * APPROACH: start generous (1024), enable CONFIG_THREAD_STACK_INFO,
 * run the application under load, then check the high-water mark via
 * the thread analyzer. Shrink to ~1.5x the observed max usage.
 *
 * These stacks include space for the thread's own local variables,
 * function call frames, ISR preemption frames (on Cortex-M the main
 * stack is used for exceptions unless PSP/MSP splitting is configured),
 * and any kernel API internal usage.
 * ----------------------------------------------------------------------- */
#define BUTTON_THREAD_STACK_SIZE  1024
#define WORKER_THREAD_STACK_SIZE  1024
#define STATUS_THREAD_STACK_SIZE  1536  /* Slightly larger: formats strings */

/* -----------------------------------------------------------------------
 * Thread Priorities
 * -----------------------------------------------------------------------
 * Zephyr uses a cooperative/preemptive priority model:
 *   - Negative values = cooperative (never preempted by the scheduler)
 *   - 0 and positive  = preemptive (can be preempted by higher priority)
 *   - Lower number    = higher priority
 *
 * Our priority assignment:
 *   Button handler (2): highest — responsive to user input
 *   Worker thread  (3): medium — processes data promptly
 *   Status report  (5): lowest — purely informational, should never
 *                        starve the other threads
 *
 * We use preemptive priorities so the scheduler can interrupt a lower-
 * priority thread when a higher-priority one becomes ready (e.g., when
 * the button semaphore is given).
 *
 * TRADE-OFF: cooperative threads have deterministic switching points
 * but require every thread to yield voluntarily. Preemptive threads
 * are safer against runaway code but need careful resource protection
 * (hence the mutex in ipc_module).
 * ----------------------------------------------------------------------- */
#define BUTTON_THREAD_PRIORITY   2
#define WORKER_THREAD_PRIORITY   3
#define STATUS_THREAD_PRIORITY   5

/* -----------------------------------------------------------------------
 * Message Queue Configuration
 * -----------------------------------------------------------------------
 * MAX_MSG_SIZE: each message is a fixed-size struct. k_msgq requires
 * knowing the element size at compile time — it does not support
 * variable-length messages (use k_pipe or k_heap for that).
 *
 * MAX_MSG_COUNT: queue depth. If the producer outruns the consumer and
 * the queue is full, k_msgq_put() can either block (K_FOREVER), fail
 * immediately (K_NO_WAIT), or timeout (K_MSEC(n)).
 *
 * A depth of 10 means we can buffer 10 button presses before the worker
 * thread must drain the queue. In practice, a human can't press a button
 * faster than ~10 Hz, so 10 is ample.
 * ----------------------------------------------------------------------- */
#define MAX_MSG_SIZE   sizeof(struct sensor_msg)
#define MAX_MSG_COUNT  10

/* -----------------------------------------------------------------------
 * Status Report Interval
 * -----------------------------------------------------------------------
 * How often the status thread prints system diagnostics. 5 seconds is
 * frequent enough to notice problems, infrequent enough to not flood
 * the UART output.
 * ----------------------------------------------------------------------- */
#define STATUS_REPORT_INTERVAL_MS  5000

/* -----------------------------------------------------------------------
 * LED Toggle Delay
 * -----------------------------------------------------------------------
 * Minimum time between LED state changes. Without this, rapid button
 * presses could toggle the LED faster than the human eye can perceive.
 * 100 ms is a comfortable visual toggle rate.
 * ----------------------------------------------------------------------- */
#define LED_TOGGLE_DELAY_MS  100

/* -----------------------------------------------------------------------
 * Message Types
 * -----------------------------------------------------------------------
 * Enumerating message types makes the IPC protocol extensible. Adding
 * a new event type is a one-line change here + a case in the worker's
 * switch statement, rather than a brittle integer convention.
 * ----------------------------------------------------------------------- */
enum msg_type {
	MSG_BUTTON_PRESSED = 0,
	MSG_BUTTON_RELEASED,
	MSG_TIMER_TICK,
	MSG_TYPE_COUNT  /* Sentinel — always last. Useful for validation. */
};

/* -----------------------------------------------------------------------
 * Sensor Message Struct
 * -----------------------------------------------------------------------
 * This is the element type for the message queue. Every field is fixed-
 * size so k_msgq can do a simple memcpy.
 *
 * timestamp: captured with k_uptime_get() at event origin. Lets the
 *   consumer know how old the event is — critical for real-time systems
 *   where stale data may need to be discarded.
 *
 * type: discriminator for the union (if we add payload variants later).
 *
 * value: generic 32-bit payload. For button events, this is the press
 *   count. For timer events, it's the tick number.
 *
 * REAL-WORLD NOTE: in production systems, this struct would often include
 * a CRC or sequence number for integrity checking, especially if the
 * queue spans a shared-memory boundary between cores.
 * ----------------------------------------------------------------------- */
struct sensor_msg {
	int64_t  timestamp;
	uint8_t  type;
	uint32_t value;
};

/* -----------------------------------------------------------------------
 * Extern declarations for kernel objects
 * -----------------------------------------------------------------------
 * These objects are DEFINED (allocated) in their owning modules and
 * DECLARED here so other modules can reference them without including
 * module-internal headers.
 *
 * WHY EXTERN: Zephyr kernel objects (semaphores, mutexes, queues) are
 * typically statically allocated (no malloc). They live in one .c file
 * and are shared via extern. This is the standard Zephyr pattern.
 * ----------------------------------------------------------------------- */
extern struct k_sem   button_sem;
extern struct k_mutex data_mutex;
extern struct k_msgq  sensor_msgq;

/* Shared counter protected by data_mutex */
extern volatile uint32_t button_press_count;

#endif /* COMMON_H */
