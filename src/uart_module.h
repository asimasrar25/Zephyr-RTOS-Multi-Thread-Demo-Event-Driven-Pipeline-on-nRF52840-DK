/*
 * uart_module.h — UART communication interface
 * ===============================================
 *
 * This module handles UART output for:
 *   - Formatted status messages
 *   - System diagnostics
 *   - Debug communication
 *
 * WHY A SEPARATE UART MODULE:
 * While Zephyr's LOG subsystem handles most output, there are cases
 * where you want direct UART control:
 *   - Custom protocol framing
 *   - Binary data output
 *   - Formatted reports that don't fit the log format
 *   - Communication with external devices (not just a terminal)
 *
 * In this demo, the UART module supplements logging with structured
 * status reports and demonstrates direct UART API usage.
 */

#ifndef UART_MODULE_H
#define UART_MODULE_H

#include <zephyr/kernel.h>

/*
 * uart_module_init() — Initialize the UART peripheral.
 *
 * Gets the UART device from devicetree and verifies it's ready.
 * Must be called from thread context before any uart_send_* functions.
 *
 * Returns 0 on success, negative errno on failure.
 */
int uart_module_init(void);

/*
 * uart_send_string() — Transmit a null-terminated string over UART.
 *
 * This is a POLLING (blocking) send — it busy-waits until each byte
 * is transmitted. For high-throughput applications, use interrupt-driven
 * or DMA-based UART APIs instead.
 *
 * Thread-safe: multiple threads can call this, but output may interleave
 * at the character level. For atomic messages, the caller should acquire
 * a mutex externally or use uart_send_report() which handles this.
 */
void uart_send_string(const char *str);

/*
 * uart_send_report() — Format and transmit a status report.
 *
 * Builds a human-readable report including:
 *   - Uptime
 *   - Button press count
 *   - Message queue utilization
 *
 * Internally acquires a mutex to ensure the report is transmitted
 * atomically (no interleaving with other UART output).
 */
void uart_send_report(uint32_t press_count, uint32_t queue_used,
		       uint32_t queue_max);

#endif /* UART_MODULE_H */
