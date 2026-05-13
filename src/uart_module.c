/*
 * uart_module.c — UART driver abstraction and formatted output
 * ==============================================================
 *
 * RTOS CONCEPTS DEMONSTRATED:
 *
 * 1. DEVICE DRIVER MODEL:
 *    Zephyr's device model uses DEVICE_DT_GET() to obtain a compile-time
 *    pointer to a device structure. The device struct contains:
 *      - The driver API (function pointers for read/write/configure)
 *      - Device-specific data and config
 *    device_is_ready() verifies the driver's init function succeeded.
 *
 * 2. POLLING vs INTERRUPT vs DMA UART:
 *    - POLLING (uart_poll_out): simplest, blocks CPU per byte.
 *      Good for: debug output, low-throughput, early boot.
 *      Bad for: high data rates, real-time threads.
 *
 *    - INTERRUPT (uart_irq_tx): CPU is freed between bytes.
 *      Good for: moderate throughput without blocking threads.
 *      Complexity: need to manage TX FIFO and ISR callbacks.
 *
 *    - DMA (uart_tx with async API): entire buffer transferred by
 *      hardware. CPU is completely free.
 *      Good for: high throughput, large transfers.
 *      Complexity: buffer lifecycle management, DMA channel config.
 *
 *    We use polling here for simplicity. In a real product, you'd
 *    use the async API for anything beyond debug messages.
 *
 * 3. THREAD SAFETY:
 *    uart_poll_out() itself is thread-safe (Zephyr UART drivers typically
 *    use a spinlock internally), but multi-byte strings can interleave if
 *    two threads print simultaneously. The uart_mutex prevents this for
 *    multi-character output.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log.h>
#include <stdio.h>
#include <string.h>

#include "uart_module.h"
#include "common.h"

LOG_MODULE_REGISTER(uart_module, LOG_LEVEL_INF);

/* -----------------------------------------------------------------------
 * Device binding
 * -----------------------------------------------------------------------
 * DEVICE_DT_GET(node_id) returns a const struct device* resolved at
 * compile time. Unlike DEVICE_DT_GET_ONE() (which searches by compatible
 * string), DT_ALIAS gives us an explicit choice of which UART to use.
 *
 * On the nRF52840 DK, uart0 is wired to the J-Link virtual COM port.
 * ----------------------------------------------------------------------- */
static const struct device *const uart_dev = DEVICE_DT_GET(DT_ALIAS(myuart));

/* Mutex to serialize multi-byte UART output across threads. */
static K_MUTEX_DEFINE(uart_mutex);

/* Scratch buffer for snprintf. 256 bytes is enough for status reports.
 * Static to avoid consuming stack space (which is precious in threads). */
static char tx_buf[256];

int uart_module_init(void)
{
	if (!device_is_ready(uart_dev)) {
		LOG_ERR("UART device not ready");
		return -ENODEV;
	}

	LOG_INF("UART module initialized (device: %s)", uart_dev->name);
	return 0;
}

/*
 * Low-level string send — polls each byte out.
 *
 * uart_poll_out() blocks until the UART TX holding register is empty,
 * then loads the next byte. On nRF52840 at 115200 baud, each byte takes
 * ~87 us. A 100-char message takes ~8.7 ms — noticeable but acceptable
 * for infrequent status reports.
 */
void uart_send_string(const char *str)
{
	if (str == NULL) {
		return;
	}

	k_mutex_lock(&uart_mutex, K_FOREVER);

	for (size_t i = 0; str[i] != '\0'; i++) {
		uart_poll_out(uart_dev, str[i]);
	}

	k_mutex_unlock(&uart_mutex);
}

void uart_send_report(uint32_t press_count, uint32_t queue_used,
		       uint32_t queue_max)
{
	int64_t uptime = k_uptime_get();
	int len;

	k_mutex_lock(&uart_mutex, K_FOREVER);

	/* Build the report in a local buffer, then send all at once.
	 * snprintf is safe against buffer overflow — it truncates and
	 * always null-terminates. */
	len = snprintf(tx_buf, sizeof(tx_buf),
		"\r\n========== SYSTEM STATUS ==========\r\n"
		" Uptime       : %lld ms\r\n"
		" Button presses: %u\r\n"
		" Queue usage   : %u / %u\r\n"
		"====================================\r\n",
		uptime, press_count, queue_used, queue_max);

	if (len > 0) {
		for (int i = 0; i < len && tx_buf[i] != '\0'; i++) {
			uart_poll_out(uart_dev, tx_buf[i]);
		}
	}

	k_mutex_unlock(&uart_mutex);
}
