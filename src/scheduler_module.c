/*
 * scheduler_module.c — Thread management, timers, and status reporting
 * =====================================================================
 *
 * RTOS CONCEPTS DEMONSTRATED:
 *
 * 1. k_thread_create():
 *    Creates a thread with:
 *    - A pre-allocated stack (K_THREAD_STACK_DEFINE)
 *    - An entry function
 *    - A priority (preemptive in our case)
 *    - Options (K_ESSENTIAL marks threads whose death is a fatal error)
 *
 *    STACK ALLOCATION: stacks are statically sized arrays placed in a
 *    special memory region. On MPU-equipped targets (like nRF52840),
 *    Zephyr can configure guard regions to detect stack overflow at
 *    the hardware level. Stack sizes must account for:
 *    - Local variables in the deepest call chain
 *    - ISR preemption frames (12 words minimum on Cortex-M)
 *    - Kernel API internal usage
 *
 * 2. k_timer:
 *    A kernel timer that fires a callback (in ISR context!) or wakes
 *    a thread at a configured interval.
 *
 *    Timer callback approach (expiry function):
 *      + No dedicated thread needed
 *      - Runs in ISR context — same restrictions as GPIO ISR
 *
 *    Thread + k_timer_status_sync approach (what we use):
 *      + Processing runs in thread context — can call any API
 *      + Natural integration with the thread's other work
 *      - Requires a dedicated thread and its stack
 *
 *    We use the thread approach because the status report does snprintf
 *    and UART output, which are too heavy for ISR context.
 *
 * 3. THREAD NAMING:
 *    k_thread_name_set() assigns a human-readable name visible in:
 *    - Debugger thread views (Segger Ozone, GDB + thread-aware scripts)
 *    - Zephyr shell "kernel threads" command
 *    - Thread analyzer output
 *    - Post-mortem crash dumps
 *    Names have no runtime cost beyond the string storage.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "scheduler_module.h"
#include "gpio_module.h"
#include "uart_module.h"
#include "ipc_module.h"
#include "common.h"

LOG_MODULE_REGISTER(scheduler_module, LOG_LEVEL_INF);

/* -----------------------------------------------------------------------
 * Thread Stack Definitions
 * -----------------------------------------------------------------------
 * K_THREAD_STACK_DEFINE allocates a byte array with:
 *   - The requested size
 *   - Platform-specific alignment (8-byte on Cortex-M)
 *   - Optional MPU guard region (if CONFIG_HW_STACK_PROTECTION=y)
 *
 * These are module-static because only this module manages thread creation.
 * ----------------------------------------------------------------------- */
static K_THREAD_STACK_DEFINE(button_stack, BUTTON_THREAD_STACK_SIZE);
static K_THREAD_STACK_DEFINE(worker_stack, WORKER_THREAD_STACK_SIZE);
static K_THREAD_STACK_DEFINE(status_stack, STATUS_THREAD_STACK_SIZE);

/* Thread control blocks. These structs hold scheduler state: priority,
 * wait queue linkage, stack pointer, etc. */
static struct k_thread button_thread_data;
static struct k_thread worker_thread_data;
static struct k_thread status_thread_data;

/* -----------------------------------------------------------------------
 * Periodic Status Timer
 * -----------------------------------------------------------------------
 * K_TIMER_DEFINE creates a timer with optional expiry and stop callbacks.
 * We pass NULL for both because we use k_timer_status_sync() in the
 * status thread instead of a callback.
 *
 * TIMER INTERNALS:
 * Zephyr timers are managed by the kernel's system clock ISR. When a
 * timer expires, the kernel either:
 *   a) Calls the expiry function in ISR context, OR
 *   b) Sets an internal counter that k_timer_status_sync() reads
 *
 * The timer resolution is bounded by the system tick period
 * (CONFIG_SYS_CLOCK_TICKS_PER_SEC, default 10000 on nRF52840 = 100 us).
 * ----------------------------------------------------------------------- */
static K_TIMER_DEFINE(status_timer, NULL, NULL);

/* Timer tick counter — used for MSG_TIMER_TICK messages */
static uint32_t timer_tick_count;

/* Heartbeat toggle state for LED1 */
static bool heartbeat_state;

int scheduler_module_init(void)
{
	k_tid_t tid;

	LOG_INF("Creating application threads...");

	/* --- Button Handler Thread ---
	 * Priority 2 (highest of our app threads) — button responsiveness
	 * is the most user-visible metric.
	 *
	 * K_ESSENTIAL: if this thread exits unexpectedly, the kernel treats
	 * it as a fatal error and halts (or triggers the fatal error handler).
	 * This is appropriate for threads that MUST run for correct operation.
	 */
	tid = k_thread_create(&button_thread_data, button_stack,
			      K_THREAD_STACK_SIZEOF(button_stack),
			      button_handler_thread_entry,
			      NULL, NULL, NULL,
			      BUTTON_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(tid, "button_handler");
	LOG_INF("  Created: button_handler (prio=%d, stack=%u)",
		BUTTON_THREAD_PRIORITY, BUTTON_THREAD_STACK_SIZE);

	/* --- Worker Thread ---
	 * Priority 3 — processes data from the queue. Runs after button
	 * handler has posted a message, but before status reporting.
	 */
	tid = k_thread_create(&worker_thread_data, worker_stack,
			      K_THREAD_STACK_SIZEOF(worker_stack),
			      worker_thread_entry,
			      NULL, NULL, NULL,
			      WORKER_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(tid, "worker");
	LOG_INF("  Created: worker (prio=%d, stack=%u)",
		WORKER_THREAD_PRIORITY, WORKER_THREAD_STACK_SIZE);

	/* --- Status Thread ---
	 * Priority 5 (lowest) — should never preempt real work.
	 * Not marked K_ESSENTIAL — status reporting is nice-to-have.
	 */
	tid = k_thread_create(&status_thread_data, status_stack,
			      K_THREAD_STACK_SIZEOF(status_stack),
			      status_thread_entry,
			      NULL, NULL, NULL,
			      STATUS_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(tid, "status_reporter");
	LOG_INF("  Created: status_reporter (prio=%d, stack=%u)",
		STATUS_THREAD_PRIORITY, STATUS_THREAD_STACK_SIZE);

	/* Start the periodic timer.
	 * k_timer_start(timer, duration, period):
	 *   duration = time until first expiry
	 *   period   = subsequent interval (0 = one-shot)
	 *
	 * The timer runs until k_timer_stop() or forever if period > 0. */
	k_timer_start(&status_timer,
		       K_MSEC(STATUS_REPORT_INTERVAL_MS),
		       K_MSEC(STATUS_REPORT_INTERVAL_MS));
	LOG_INF("Status timer started (interval=%d ms)",
		STATUS_REPORT_INTERVAL_MS);

	return 0;
}

/* -----------------------------------------------------------------------
 * Status Thread — Periodic System Monitor
 * -----------------------------------------------------------------------
 * DESIGN:
 * This thread combines two wake-up sources:
 *   1. k_timer_status_sync() — blocks until the timer expires
 *   2. The timer also sends a message to the worker thread to demonstrate
 *      multi-source message queues
 *
 * WHAT IT REPORTS:
 *   - System uptime
 *   - Button press count (reads under mutex)
 *   - Message queue utilization (how full the queue is)
 *   - Heartbeat LED toggle (visual proof the RTOS is alive)
 *
 * WHY HEARTBEAT:
 * A blinking LED is the simplest watchdog indicator. If it stops blinking,
 * either the thread is stuck or the system has crashed. In production,
 * you'd feed an actual hardware watchdog timer (WDT) instead.
 *
 * QUEUE UTILIZATION:
 * k_msgq_num_used_get() returns how many messages are in the queue.
 * If this number is consistently close to MAX_MSG_COUNT, the worker
 * thread is not keeping up — a sign that its priority needs raising
 * or its processing needs optimizing.
 * ----------------------------------------------------------------------- */
void status_thread_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	uint32_t count;
	uint32_t queue_used;
	struct sensor_msg timer_msg;

	LOG_INF("Status thread started (priority %d, interval %d ms)",
		k_thread_priority_get(k_current_get()),
		STATUS_REPORT_INTERVAL_MS);

	while (1) {
		/* BLOCKING WAIT on timer — k_timer_status_sync() sleeps
		 * the thread until the timer's expiry count increments.
		 * Returns the number of timer periods elapsed since last
		 * sync (usually 1, but >1 if this thread was starved). */
		uint32_t periods = k_timer_status_sync(&status_timer);
		if (periods > 1) {
			LOG_WRN("Status thread missed %u timer periods "
				"— system may be overloaded", periods - 1);
		}

		/* Read shared data under mutex */
		k_mutex_lock(&data_mutex, K_FOREVER);
		count = button_press_count;
		k_mutex_unlock(&data_mutex);

		/* Query message queue depth */
		queue_used = k_msgq_num_used_get(&sensor_msgq);

		/* Send status report over UART */
		uart_send_report(count, queue_used, MAX_MSG_COUNT);

		/* Log the same info through the logging subsystem (goes to
		 * UART via the log backend, but with timestamps and module
		 * prefix formatting). Demonstrates dual output paths. */
		LOG_INF("Status: uptime=%lld ms, presses=%u, queue=%u/%u",
			k_uptime_get(), count, queue_used, MAX_MSG_COUNT);

		/* Heartbeat: toggle LED1 */
		heartbeat_state = !heartbeat_state;
		led1_set(heartbeat_state);

		/* Send a timer tick message to the worker thread.
		 * This demonstrates that the message queue can receive
		 * from multiple producers (button thread + status thread).
		 * Use K_NO_WAIT — if the queue is full, drop silently.
		 * Timer ticks are informational; losing one is not critical. */
		timer_tick_count++;
		timer_msg.timestamp = k_uptime_get();
		timer_msg.type = MSG_TIMER_TICK;
		timer_msg.value = timer_tick_count;

		if (k_msgq_put(&sensor_msgq, &timer_msg, K_NO_WAIT) != 0) {
			LOG_DBG("Timer message dropped — queue full");
		}
	}
}
