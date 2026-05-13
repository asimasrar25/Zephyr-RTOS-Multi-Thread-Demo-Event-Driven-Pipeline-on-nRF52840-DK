/*
 * main.c — Application entry point
 * ==================================
 *
 * ZEPHYR BOOT SEQUENCE:
 * 1. Reset vector → Cortex-M startup code (in Zephyr's arch/ layer)
 * 2. Hardware init: clocks, MPU, FPU, interrupt controller
 * 3. Kernel init: scheduler, idle thread, system workqueue
 * 4. Driver init: devices are initialized by priority level
 *    (PRE_KERNEL_1 → PRE_KERNEL_2 → POST_KERNEL → APPLICATION)
 * 5. main() is called in the context of the "main" thread
 *    (priority CONFIG_MAIN_THREAD_PRIORITY, default 0)
 *
 * By the time main() runs:
 *   - All devicetree-declared drivers are initialized
 *   - The scheduler is running
 *   - The system clock is ticking
 *   - The logging subsystem is ready
 *
 * main() THREAD:
 * After main() returns, the main thread terminates. This is fine — our
 * application threads (created in scheduler_module_init) carry the work.
 * The main thread's stack is reclaimed by the kernel.
 *
 * INITIALIZATION ORDER:
 * Modules are initialized in dependency order:
 *   1. IPC (kernel objects) — no dependencies
 *   2. UART — needed by status thread
 *   3. GPIO — registers ISR that gives button_sem (defined by IPC)
 *   4. Scheduler — creates threads that use all of the above
 *
 * If any init step fails, we log the error and halt. In a production
 * system, you might attempt recovery or enter a safe state.
 *
 * =====================================================================
 *
 * OVERALL ARCHITECTURE:
 *
 *  ┌─────────────────────────────────────────────────────────────────┐
 *  │                    Hardware (nRF52840 DK)                       │
 *  │  Button0 (P0.11)   LED0 (P0.13)   LED1 (P0.14)   UART0       │
 *  └──────┬──────────────────┬──────────────┬───────────────┬───────┘
 *         │                  │              │               │
 *  ┌──────▼──────┐    ┌─────▼─────┐  ┌─────▼─────┐  ┌─────▼──────┐
 *  │  GPIO ISR   │    │ led_set() │  │ led1_set()│  │ uart_poll  │
 *  │ (IRQ ctx)   │    │           │  │           │  │ _out()     │
 *  └──────┬──────┘    └─────▲─────┘  └─────▲─────┘  └─────▲──────┘
 *         │                 │              │               │
 *    k_sem_give()      led_toggle()   heartbeat       uart_send
 *         │                 │              │           _report()
 *  ┌──────▼──────┐    ┌────┴────┐   ┌─────┴──────┐        │
 *  │   Button    │    │ Worker  │   │  Status    │────────┘
 *  │   Thread    │    │ Thread  │   │  Thread    │
 *  │  (prio 2)   │    │ (prio 3)│   │  (prio 5)  │
 *  └──────┬──────┘    └────▲────┘   └─────▲──────┘
 *         │                │               │
 *    k_msgq_put()     k_msgq_get()   k_timer_status
 *         │                │           _sync()
 *  ┌──────▼────────────────┴──┐   ┌───────┴──────┐
 *  │     sensor_msgq          │   │ status_timer  │
 *  │  (10-deep ring buffer)   │   │ (5s period)   │
 *  └──────────────────────────┘   └───────────────┘
 *
 *  DATA FLOW:
 *  Button Press → GPIO ISR → semaphore → Button Thread → msgq → Worker
 *  Timer Tick   → k_timer → Status Thread → msgq → Worker (also UART)
 *
 * =====================================================================
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "common.h"
#include "gpio_module.h"
#include "uart_module.h"
#include "ipc_module.h"
#include "scheduler_module.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/*
 * Banner printed at startup. Helps identify the firmware version when
 * connecting to a serial terminal. In production, include git hash
 * and build timestamp.
 */
static void print_banner(void)
{
	LOG_INF("================================================");
	LOG_INF("  Zephyr RTOS Multi-Thread Demo");
	LOG_INF("  Board: %s", CONFIG_BOARD);
	LOG_INF("  Zephyr: %s", KERNEL_VERSION_STRING);
	LOG_INF("================================================");
}

int main(void)
{
	int ret;

	print_banner();

	/* --- Phase 1: IPC Objects ---
	 * Initialize semaphore, mutex, message queue. These must exist
	 * before any thread tries to use them. Since we used K_*_DEFINE
	 * macros, they're already structurally initialized, but
	 * ipc_module_init() resets runtime state (purges queue, zeros
	 * counter). */
	LOG_INF("Initializing IPC module...");
	ret = ipc_module_init();
	if (ret != 0) {
		LOG_ERR("IPC init failed: %d — halting", ret);
		return ret;
	}

	/* --- Phase 2: UART ---
	 * Must be ready before status thread starts, since the status
	 * thread calls uart_send_report(). */
	LOG_INF("Initializing UART module...");
	ret = uart_module_init();
	if (ret != 0) {
		LOG_ERR("UART init failed: %d — halting", ret);
		return ret;
	}

	/* --- Phase 3: GPIO ---
	 * Configures LED output and button input with interrupt. The ISR
	 * is registered here but won't cause issues even if it fires
	 * immediately — it just gives button_sem, and the button thread
	 * (not yet created) will pick it up when it starts. */
	LOG_INF("Initializing GPIO module...");
	ret = gpio_module_init();
	if (ret != 0) {
		LOG_ERR("GPIO init failed: %d — halting", ret);
		return ret;
	}

	/* --- Phase 4: Create and Start Threads ---
	 * This is the last init step. Threads begin executing immediately
	 * (K_NO_WAIT). The scheduler will preempt main() if any new thread
	 * has higher priority. Since main() runs at priority 0 and our
	 * threads are at 2, 3, 5 — main actually has higher priority and
	 * will finish before yielding. */
	LOG_INF("Initializing scheduler module...");
	ret = scheduler_module_init();
	if (ret != 0) {
		LOG_ERR("Scheduler init failed: %d — halting", ret);
		return ret;
	}

	LOG_INF("All modules initialized — system running");
	LOG_INF("Press Button 0 to trigger the event pipeline");
	LOG_INF("Watch LED0 toggle on press, LED1 blink as heartbeat");

	/* main() returns here. The main thread terminates and its resources
	 * are freed. The application continues running on the threads
	 * created by scheduler_module_init().
	 *
	 * ALTERNATIVE: some applications keep main() alive in an infinite
	 * loop doing idle work or watchdog feeding. We don't need that here
	 * because the status thread handles periodic monitoring. */
	return 0;
}
