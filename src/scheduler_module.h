/*
 * scheduler_module.h — Thread creation, timer, and status reporting
 * ==================================================================
 *
 * This module is responsible for:
 *   1. Creating and starting all application threads
 *   2. Managing the periodic status timer (k_timer)
 *   3. Running the status report thread (lowest priority)
 *
 * WHY "SCHEDULER MODULE":
 * This module doesn't implement a scheduler (Zephyr's kernel does that).
 * It manages the application's thread topology — which threads exist,
 * how they're configured, and how the periodic timer interacts with them.
 * Think of it as the application's "thread orchestrator."
 *
 * THREAD CREATION STRATEGIES IN ZEPHYR:
 * 1. K_THREAD_DEFINE: static, created at boot before main() runs.
 *    Pro: no init ordering issues. Con: always consumes RAM even if
 *    the thread is conditionally needed.
 *
 * 2. k_thread_create(): dynamic, called at runtime.
 *    Pro: can be conditional, parameterized. Con: must be called in the
 *    right order (after dependencies are initialized).
 *
 * We use k_thread_create() here because it's more explicit and
 * educational — you can see exactly when each thread starts and with
 * what parameters. In production, K_THREAD_DEFINE is often cleaner
 * for always-on threads.
 */

#ifndef SCHEDULER_MODULE_H
#define SCHEDULER_MODULE_H

#include <zephyr/kernel.h>

/*
 * scheduler_module_init() — Create all application threads and start the
 * periodic status timer.
 *
 * Must be called AFTER gpio_module_init(), uart_module_init(), and
 * ipc_module_init() — threads start running immediately and may use
 * those modules.
 *
 * Thread creation order doesn't affect execution order — the scheduler
 * picks the highest-priority ready thread. But initializing dependencies
 * first prevents a race where a thread runs before its resources exist.
 *
 * Returns 0 on success.
 */
int scheduler_module_init(void);

/*
 * status_thread_entry() — Periodic system status reporter.
 *
 * Wakes up every STATUS_REPORT_INTERVAL_MS, gathers system metrics,
 * and outputs them over UART. Also blinks LED1 as a heartbeat.
 *
 * This thread runs at the lowest priority — it should never interfere
 * with button handling or data processing.
 */
void status_thread_entry(void *p1, void *p2, void *p3);

#endif /* SCHEDULER_MODULE_H */
