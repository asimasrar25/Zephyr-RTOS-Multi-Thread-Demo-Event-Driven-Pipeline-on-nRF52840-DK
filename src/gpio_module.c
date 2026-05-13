/*
 * gpio_module.c — GPIO hardware abstraction (LED + Button with ISR)
 * ==================================================================
 *
 * RTOS CONCEPTS DEMONSTRATED:
 *
 * 1. INTERRUPT SERVICE ROUTINE (ISR):
 *    The button callback runs in ISR context — it has no thread, no
 *    scheduler, and a very small stack (often the MSP on Cortex-M).
 *    You must NEVER:
 *      - Call blocking APIs (k_sleep, k_sem_take with timeout)
 *      - Allocate memory (k_malloc)
 *      - Do floating-point math (on cores without lazy FP stacking)
 *      - Spend more than a few microseconds
 *    You CAN:
 *      - k_sem_give() — always safe, just sets a flag
 *      - k_msgq_put() with K_NO_WAIT — enqueues if space available
 *      - Set global flags (volatile)
 *
 * 2. ISR-TO-THREAD SIGNALING (Semaphore):
 *    The ISR gives button_sem → the button thread takes it.
 *    This is the canonical "deferred interrupt processing" pattern.
 *    The semaphore acts as a binary signal (max count 1, start count 0).
 *
 *    WHY SEMAPHORE vs. OTHER MECHANISMS:
 *    - k_poll: more flexible but heavier (tracks multiple events)
 *    - k_msgq: could send data from ISR, but the ISR would need to
 *      construct a message, which we want to avoid
 *    - k_fifo: heap-allocated items — unsuitable for ISR
 *    - k_event: bitfield-based — good for multiple flags, overkill here
 *    A semaphore is the simplest tool that does the job.
 *
 * 3. DEBOUNCING:
 *    Mechanical buttons bounce (contact oscillates for 5-50 ms).
 *    Without debouncing, a single press generates multiple interrupts.
 *    We debounce in the thread (not ISR) using k_uptime_get().
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "gpio_module.h"
#include "common.h"

/* Register this module with the logging subsystem at INFO level.
 * The string "gpio_module" appears as a prefix in log output, making it
 * easy to filter with log_filter_set() or at compile time. */
LOG_MODULE_REGISTER(gpio_module, LOG_LEVEL_INF);

/* -----------------------------------------------------------------------
 * Devicetree Node Bindings
 * -----------------------------------------------------------------------
 * DT_ALIAS(myled0) resolves to the node that "myled0" points to in the
 * overlay. GPIO_DT_SPEC_GET() extracts the gpio controller device pointer,
 * pin number, and flags into a struct gpio_dt_spec — a compile-time
 * constant struct.
 *
 * This is the Zephyr-idiomatic way to reference hardware. Hardcoding
 * pin numbers (e.g., gpio_pin_configure(gpio0, 13, ...)) is an anti-
 * pattern because it breaks portability and is error-prone.
 * ----------------------------------------------------------------------- */
static const struct gpio_dt_spec led0 = GPIO_DT_SPEC_GET(DT_ALIAS(myled0), gpios);
static const struct gpio_dt_spec led1 = GPIO_DT_SPEC_GET(DT_ALIAS(myled1), gpios);
static const struct gpio_dt_spec button0 = GPIO_DT_SPEC_GET(DT_ALIAS(mybutton0), gpios);

/* -----------------------------------------------------------------------
 * GPIO Callback Structure
 * -----------------------------------------------------------------------
 * Zephyr's GPIO driver uses a callback list per port. gpio_init_callback()
 * ties a callback function + pin mask into this struct. gpio_add_callback()
 * registers it with the driver. When the configured interrupt fires, the
 * driver walks its callback list and invokes matching entries.
 *
 * This struct must remain valid for the lifetime of the callback — hence
 * static storage duration (not stack).
 * ----------------------------------------------------------------------- */
static struct gpio_callback button_cb_data;

/* Debounce guard: ignore interrupts within this window after the last
 * accepted press. 200 ms is conservative but reliable. */
#define DEBOUNCE_MS 200
static int64_t last_press_time;

/* -----------------------------------------------------------------------
 * Button ISR Callback
 * -----------------------------------------------------------------------
 * This function executes in INTERRUPT CONTEXT. Observe:
 *   - No blocking calls
 *   - No logging (LOG_INF uses deferred mode, but the recommendation is
 *     to avoid it in ISRs if possible — use k_sem_give instead)
 *   - Only a semaphore give
 *
 * Parameters:
 *   dev  — the GPIO port device (gpio0)
 *   cb   — pointer to the gpio_callback struct
 *   pins — bitmask of pins that triggered (bit N = pin N)
 * ----------------------------------------------------------------------- */
static void button_pressed_isr(const struct device *dev,
				struct gpio_callback *cb,
				uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	/* Wake up the button handler thread. If the semaphore is already
	 * at its max count (1), this is a no-op — the thread already has
	 * a pending wakeup and will process it. No events are lost because
	 * we're using the semaphore as a binary signal, not a counter. */
	k_sem_give(&button_sem);
}

/* -----------------------------------------------------------------------
 * GPIO Initialization
 * ----------------------------------------------------------------------- */
int gpio_module_init(void)
{
	int ret;

	/* --- LED0 Setup --- */
	if (!gpio_is_ready_dt(&led0)) {
		LOG_ERR("LED0 GPIO device not ready");
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&led0, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to configure LED0: %d", ret);
		return ret;
	}

	/* --- LED1 Setup --- */
	if (!gpio_is_ready_dt(&led1)) {
		LOG_ERR("LED1 GPIO device not ready");
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&led1, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to configure LED1: %d", ret);
		return ret;
	}

	/* --- Button0 Setup ---
	 * Configure as input with the flags from devicetree (which includes
	 * GPIO_PULL_UP on the nRF52840 DK). Then enable edge-triggered
	 * interrupt on the falling edge (button press = active low). */
	if (!gpio_is_ready_dt(&button0)) {
		LOG_ERR("Button0 GPIO device not ready");
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&button0, GPIO_INPUT);
	if (ret < 0) {
		LOG_ERR("Failed to configure Button0: %d", ret);
		return ret;
	}

	ret = gpio_pin_interrupt_configure_dt(&button0, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to configure Button0 interrupt: %d", ret);
		return ret;
	}

	/* Register the ISR callback. BIT(button0.pin) tells the driver
	 * which pin(s) this callback cares about. A single callback can
	 * monitor multiple pins by ORing bits. */
	gpio_init_callback(&button_cb_data, button_pressed_isr, BIT(button0.pin));
	ret = gpio_add_callback(button0.port, &button_cb_data);
	if (ret < 0) {
		LOG_ERR("Failed to add Button0 callback: %d", ret);
		return ret;
	}

	LOG_INF("GPIO module initialized — LED0, LED1, Button0 ready");
	return 0;
}

/* -----------------------------------------------------------------------
 * LED Control Functions
 * -----------------------------------------------------------------------
 * gpio_pin_set_dt() writes the output latch. The _dt variant applies
 * the active-low/active-high flags from the devicetree automatically.
 * ----------------------------------------------------------------------- */
void led_set(bool state)
{
	gpio_pin_set_dt(&led0, (int)state);
}

void led_toggle(void)
{
	gpio_pin_toggle_dt(&led0);
}

void led1_set(bool state)
{
	gpio_pin_set_dt(&led1, (int)state);
}

/* -----------------------------------------------------------------------
 * Button Handler Thread
 * -----------------------------------------------------------------------
 * THREAD LIFECYCLE:
 *   1. Pend on button_sem (blocks until ISR gives it)
 *   2. Check debounce window
 *   3. Lock data_mutex, increment counter, unlock
 *   4. Construct a message and post to sensor_msgq
 *   5. Loop back to step 1
 *
 * WHY MUTEX FOR THE COUNTER:
 * button_press_count is read by the status thread. Without a mutex,
 * a 32-bit increment on Cortex-M is not guaranteed atomic if the
 * compiler emits a read-modify-write sequence and the status thread
 * preempts between the read and write. The mutex serializes access.
 *
 * ALTERNATIVE: use atomic_inc() from <zephyr/sys/atomic.h> for a
 * single counter. We use a mutex here to demonstrate the pattern,
 * which scales to protecting multiple related fields.
 * ----------------------------------------------------------------------- */
void button_handler_thread_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	struct sensor_msg msg;
	int64_t now;

	LOG_INF("Button handler thread started (priority %d)",
		k_thread_priority_get(k_current_get()));

	while (1) {
		/* BLOCKING WAIT — this thread consumes zero CPU while
		 * waiting. The scheduler removes it from the ready queue
		 * and only re-adds it when k_sem_give() is called. */
		k_sem_take(&button_sem, K_FOREVER);

		/* Software debounce: ignore if within the debounce window */
		now = k_uptime_get();
		if ((now - last_press_time) < DEBOUNCE_MS) {
			continue;
		}
		last_press_time = now;

		/* --- Critical Section ---
		 * k_mutex_lock with K_FOREVER blocks until the mutex is
		 * available. Zephyr mutexes support PRIORITY INHERITANCE:
		 * if a high-priority thread blocks on a mutex held by a
		 * low-priority thread, the holder's priority is temporarily
		 * boosted. This prevents PRIORITY INVERSION — the classic
		 * RTOS bug that caused the Mars Pathfinder resets in 1997. */
		k_mutex_lock(&data_mutex, K_FOREVER);
		button_press_count++;
		uint32_t count = button_press_count;
		k_mutex_unlock(&data_mutex);

		LOG_INF("Button pressed! Count: %u", count);

		/* Construct and send message to worker thread */
		msg.timestamp = now;
		msg.type = MSG_BUTTON_PRESSED;
		msg.value = count;

		/* k_msgq_put copies the message into the queue's internal
		 * ring buffer. K_MSEC(100) means: if the queue is full,
		 * wait up to 100 ms for space. If still full, log an error.
		 *
		 * TRADE-OFF: K_NO_WAIT would drop the message silently.
		 * K_FOREVER could deadlock if the consumer is stuck.
		 * A bounded timeout is the pragmatic middle ground. */
		if (k_msgq_put(&sensor_msgq, &msg, K_MSEC(100)) != 0) {
			LOG_ERR("Message queue full — dropped button event %u", count);
		}
	}
}
