/*
 * ipc_module.c — IPC kernel objects and worker thread
 * =====================================================
 *
 * RTOS CONCEPTS DEMONSTRATED:
 *
 * 1. MESSAGE QUEUE (k_msgq):
 *    A fixed-size, copy-based FIFO. The producer (button thread) copies
 *    a struct sensor_msg into the queue; the consumer (worker thread)
 *    copies it out. The queue owns a contiguous ring buffer — no heap
 *    allocation, no pointers to manage.
 *
 *    KEY PROPERTIES:
 *    - Thread-safe by design (internal locking)
 *    - ISR-safe for k_msgq_put with K_NO_WAIT
 *    - Fixed element size — set at compile time
 *    - Bounded — known worst-case memory usage
 *
 *    WHEN TO USE k_msgq vs k_fifo:
 *    - k_msgq: fixed-size messages, no heap, deterministic memory
 *    - k_fifo: variable-size, heap-allocated, more flexible but
 *              fragmentation risk and non-deterministic allocation time
 *    For real-time systems, k_msgq is preferred because its memory
 *    behavior is fully predictable at compile time.
 *
 * 2. MUTEX (k_mutex):
 *    Protects button_press_count from concurrent read-modify-write.
 *    Zephyr mutexes provide:
 *    - PRIORITY INHERITANCE: prevents priority inversion
 *    - RE-ENTRANCY: same thread can lock the same mutex recursively
 *    - OWNERSHIP: only the owner can unlock (unlike semaphore)
 *
 *    MUTEX vs SEMAPHORE for mutual exclusion:
 *    - Mutex: has ownership, priority inheritance, re-entrant → use for
 *      protecting shared data
 *    - Binary semaphore: no ownership, no priority inheritance → use for
 *      signaling between threads/ISRs, NOT for mutual exclusion
 *
 * 3. SEMAPHORE (k_sem):
 *    Used here as a binary signal (initial=0, limit=1).
 *    - ISR gives → thread takes
 *    - If given multiple times before take, count saturates at limit
 *    - k_sem_take(K_FOREVER) puts thread to sleep — zero CPU usage
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ipc_module.h"
#include "gpio_module.h"
#include "common.h"

LOG_MODULE_REGISTER(ipc_module, LOG_LEVEL_INF);

/* -----------------------------------------------------------------------
 * Kernel Object Definitions (Storage Allocation)
 * -----------------------------------------------------------------------
 * K_SEM_DEFINE, K_MUTEX_DEFINE, K_MSGQ_DEFINE are macros that:
 *   1. Declare the struct (globally visible due to no 'static')
 *   2. Place it in a special linker section
 *   3. Register it with kernel object tracking (for userspace, if enabled)
 *   4. Initialize it — ready to use before main() runs
 *
 * Static initialization is preferred over runtime k_sem_init() etc.
 * because:
 *   - Objects are ready at boot — no init ordering dependencies
 *   - The compiler can optimize access (known addresses)
 *   - No possibility of forgetting to call init
 * ----------------------------------------------------------------------- */

/*
 * button_sem: ISR → button thread signaling.
 * Initial count: 0 (thread will block immediately on first take)
 * Max count: 1 (binary semaphore behavior — extra gives are lost, which
 * is fine because the button thread re-checks the button state anyway)
 */
K_SEM_DEFINE(button_sem, 0, 1);

/*
 * data_mutex: protects button_press_count and any future shared state.
 * Mutexes always start unlocked.
 */
K_MUTEX_DEFINE(data_mutex);

/*
 * sensor_msgq: ring buffer for struct sensor_msg elements.
 * K_MSGQ_DEFINE allocates a static buffer of MAX_MSG_COUNT * MAX_MSG_SIZE
 * bytes and initializes the queue metadata.
 *
 * Memory layout (for MAX_MSG_COUNT=10, MAX_MSG_SIZE=13):
 *   [msg0|msg1|msg2|msg3|msg4|msg5|msg6|msg7|msg8|msg9]
 *   ← 130 bytes of static RAM, alignment-padded →
 *
 * The queue maintains read and write pointers that wrap around.
 */
K_MSGQ_DEFINE(sensor_msgq, MAX_MSG_SIZE, MAX_MSG_COUNT, 4);

/* Shared button press counter. volatile because it is accessed from
 * multiple thread contexts (even though mutex serializes access, volatile
 * prevents the compiler from caching the value in a register across
 * mutex boundaries). */
volatile uint32_t button_press_count;

int ipc_module_init(void)
{
	button_press_count = 0;

	/* Purge any stale messages from a previous run (relevant if the
	 * application uses sys_reboot() without full re-initialization). */
	k_msgq_purge(&sensor_msgq);

	LOG_INF("IPC module initialized — sem, mutex, msgq ready");
	LOG_INF("  Message queue: %u slots x %u bytes each",
		MAX_MSG_COUNT, (uint32_t)MAX_MSG_SIZE);
	return 0;
}

/* -----------------------------------------------------------------------
 * Worker Thread — Message Queue Consumer
 * -----------------------------------------------------------------------
 * PATTERN: Producer-Consumer
 *
 *   [Button Thread] ---msg--→ [Message Queue] ---msg--→ [Worker Thread]
 *        (producer)              (buffer)                 (consumer)
 *
 * The queue decouples the producer from the consumer:
 *   - Producer doesn't block if consumer is slow (up to queue depth)
 *   - Consumer processes at its own rate
 *   - Neither needs to know the other's scheduling details
 *
 * This is fundamental to RTOS design — asynchronous communication
 * between threads with different priorities and timing requirements.
 *
 * PROCESSING PIPELINE:
 *   1. Block on k_msgq_get() — thread sleeps, zero CPU
 *   2. Receive message — check type
 *   3. For button events: toggle LED, log event details
 *   4. For timer events: log tick (placeholder for sensor sampling, etc.)
 *   5. Calculate message latency (current time - timestamp in message)
 *   6. Loop
 * ----------------------------------------------------------------------- */
void worker_thread_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	struct sensor_msg msg;
	int64_t latency;

	LOG_INF("Worker thread started (priority %d)",
		k_thread_priority_get(k_current_get()));

	while (1) {
		/* BLOCKING RECEIVE — this is the consumer side of k_msgq.
		 * K_FOREVER means sleep until a message is available.
		 * The scheduler places this thread in the msgq's wait queue
		 * and does not run it until k_msgq_put() deposits a message. */
		int ret = k_msgq_get(&sensor_msgq, &msg, K_FOREVER);

		if (ret != 0) {
			LOG_ERR("k_msgq_get failed: %d", ret);
			continue;
		}

		/* Calculate end-to-end latency: how long the message sat
		 * in the queue. In a real system, high latency indicates
		 * the consumer thread is under-prioritized or overloaded. */
		latency = k_uptime_get() - msg.timestamp;

		switch (msg.type) {
		case MSG_BUTTON_PRESSED:
			LOG_INF("Worker: processing button press #%u "
				"(latency: %lld ms)", msg.value, latency);

			/* Toggle LED — the visible output of the entire
			 * ISR → semaphore → button thread → queue → worker
			 * pipeline. Each press flips the LED state. */
			led_toggle();

			/* Enforce minimum toggle interval to prevent
			 * invisible rapid toggling. */
			k_sleep(K_MSEC(LED_TOGGLE_DELAY_MS));
			break;

		case MSG_TIMER_TICK:
			LOG_DBG("Worker: timer tick #%u (latency: %lld ms)",
				msg.value, latency);
			break;

		default:
			LOG_WRN("Worker: unknown message type %u", msg.type);
			break;
		}
	}
}
