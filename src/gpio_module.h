/*
 * gpio_module.h — GPIO (LED + Button) interface
 * ================================================
 *
 * This module owns all direct GPIO hardware interaction:
 *   - LED initialization and control
 *   - Button initialization and interrupt setup
 *   - The ISR callback (registered with the GPIO driver)
 *   - The button handler thread (woken by the ISR via semaphore)
 *
 * SEPARATION OF CONCERNS:
 * The ISR is intentionally minimal — it gives a semaphore and returns.
 * The button thread does the actual work (debouncing, counting, sending
 * messages). This is the #1 rule of embedded ISR design: get in, signal,
 * get out.
 *
 * WHY A SEPARATE MODULE:
 * GPIO code is inherently hardware-specific. Isolating it here means
 * porting to a different board only requires changing this module (and
 * the overlay), not the IPC or scheduler logic.
 */

#ifndef GPIO_MODULE_H
#define GPIO_MODULE_H

#include <zephyr/kernel.h>

/*
 * gpio_module_init() — Configure LED and button hardware.
 *
 * Must be called from thread context (not ISR) because:
 *   - gpio_pin_configure() may sleep on some platforms
 *   - Logging during init would deadlock if called from ISR
 *
 * Returns 0 on success, negative errno on failure.
 */
int gpio_module_init(void);

/*
 * led_set() — Set LED0 to the given state.
 *
 * state: true = ON, false = OFF
 *
 * The GPIO_ACTIVE_LOW flag in the devicetree handles polarity inversion
 * automatically, so true always means "LED is lit" regardless of the
 * electrical connection.
 */
void led_set(bool state);

/*
 * led_toggle() — Flip LED0 state.
 *
 * Uses gpio_pin_toggle_dt() which reads the current output latch and
 * inverts it. Atomic with respect to the GPIO peripheral (single
 * register write on nRF52840).
 */
void led_toggle(void);

/*
 * led1_set() — Control secondary LED (LED1).
 *
 * Used by the status thread as a heartbeat indicator — a quick visual
 * confirmation that the RTOS is still scheduling.
 */
void led1_set(bool state);

/*
 * button_handler_thread_entry() — Thread function for button processing.
 *
 * This thread pends on button_sem (given by the GPIO ISR), performs
 * software debouncing, increments the press count under mutex protection,
 * and posts a message to the sensor queue.
 *
 * Parameters p1, p2, p3 are required by the k_thread API signature but
 * unused here.
 */
void button_handler_thread_entry(void *p1, void *p2, void *p3);

#endif /* GPIO_MODULE_H */
