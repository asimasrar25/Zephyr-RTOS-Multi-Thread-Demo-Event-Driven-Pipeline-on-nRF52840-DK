/*
 * ipc_module.h — Inter-Process Communication (IPC) interface
 * ============================================================
 *
 * This module owns the shared synchronization and communication objects:
 *   - button_sem:      ISR → button thread signaling (binary semaphore)
 *   - data_mutex:      protects shared data (button_press_count)
 *   - sensor_msgq:     button thread → worker thread message passing
 *   - button_press_count: shared counter
 *
 * It also provides the WORKER THREAD, which:
 *   1. Blocks on the message queue waiting for events
 *   2. Processes each event (toggles LED, logs results)
 *   3. Demonstrates consumer-side IPC patterns
 *
 * WHY A DEDICATED IPC MODULE:
 * Centralizing kernel objects (semaphores, mutexes, queues) in one place:
 *   - Makes dependencies between threads explicit and auditable
 *   - Avoids initialization ordering bugs
 *   - Simplifies testing (mock this module to test other modules in isolation)
 *
 * ZEPHYR IPC PRIMITIVES COMPARISON:
 * ┌─────────────┬────────────────┬───────────────────────────────────────┐
 * │ Primitive   │ ISR-safe give? │ Best use case                        │
 * ├─────────────┼────────────────┼───────────────────────────────────────┤
 * │ k_sem       │ Yes            │ Binary/counting signal               │
 * │ k_mutex     │ No             │ Mutual exclusion with priority inh.  │
 * │ k_msgq      │ Put: yes*      │ Fixed-size message passing           │
 * │ k_fifo      │ Yes            │ Variable-size, heap-allocated items  │
 * │ k_pipe      │ Partially      │ Byte-stream communication           │
 * │ k_event     │ Yes            │ Multi-flag signaling                 │
 * │ k_condvar   │ No             │ Condition wait on mutex              │
 * └─────────────┴────────────────┴───────────────────────────────────────┘
 * * k_msgq_put is ISR-safe only with K_NO_WAIT
 */

#ifndef IPC_MODULE_H
#define IPC_MODULE_H

#include <zephyr/kernel.h>

/*
 * ipc_module_init() — Initialize all IPC kernel objects.
 *
 * Semaphore, mutex, and message queue are defined with K_*_DEFINE macros
 * (statically initialized), so this function handles any runtime-only
 * setup and validation.
 *
 * Returns 0 on success.
 */
int ipc_module_init(void);

/*
 * worker_thread_entry() — Consumer thread for the message queue.
 *
 * Blocks on k_msgq_get(), processes each message by type, and toggles
 * LED0 on button press events. This demonstrates the classic producer-
 * consumer pattern in RTOS design.
 */
void worker_thread_entry(void *p1, void *p2, void *p3);

#endif /* IPC_MODULE_H */
