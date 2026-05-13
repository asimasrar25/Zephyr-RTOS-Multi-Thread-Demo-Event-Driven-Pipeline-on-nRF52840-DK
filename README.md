# Zephyr RTOS Multi-Thread Demo

![Zephyr](https://img.shields.io/badge/Zephyr%20RTOS-v3.x-blue)
![Board](https://img.shields.io/badge/Board-nRF52840%20DK-green)
![License](https://img.shields.io/badge/License-Apache%202.0-orange)
![Language](https://img.shields.io/badge/Language-C-lightgrey)

A production-grade Zephyr RTOS application demonstrating multi-threading, inter-thread communication, GPIO interrupts, UART output, and periodic timers — targeting the **nRF52840 DK**.

Inspired by the concepts taught in [Shawn Hymel's Introduction to RTOS](https://www.youtube.com/playlist?list=PLEBQazB0HUyQ4hAPU1cJED6t3DU0h34bz) YouTube course.

---

## Table of Contents

- [Project Overview](#project-overview)
- [Architecture](#architecture)
- [Thread Model](#thread-model)
- [RTOS Primitives Used](#rtos-primitives-used)
- [Module Descriptions](#module-descriptions)
- [Project Structure](#project-structure)
- [Build & Flash Instructions](#build--flash-instructions)
- [Expected Output](#expected-output)
- [Real-World Relevance](#real-world-relevance)
- [Porting to Another Board](#porting-to-another-board)
- [Diagrams](#diagrams)
- [License](#license)

---

## Project Overview

This application implements a complete event-driven pipeline:

1. **Button press** → hardware interrupt fires
2. **GPIO ISR** → gives a semaphore (deferred interrupt processing)
3. **Button handler thread** → wakes up, debounces, sends message to queue
4. **Worker thread** → receives message, toggles LED, logs event
5. **Status thread** → periodically reports system health over UART

This demonstrates the core RTOS concepts: thread scheduling, ISR-to-thread signaling, producer-consumer queues, mutual exclusion, and periodic timers.

---

## Architecture

```
┌─────────────────────────────────────────────────────────────────────┐
│                      Hardware (nRF52840 DK)                         │
│   Button0 (P0.11)    LED0 (P0.13)    LED1 (P0.14)    UART0        │
└───────┬───────────────────┬───────────────┬───────────────┬────────┘
        │                   │               │               │
 ┌──────▼───────┐     ┌────▼─────┐   ┌─────▼─────┐   ┌────▼───────┐
 │   GPIO ISR   │     │ led_set()│   │ led1_set()│   │uart_poll   │
 │  (IRQ ctx)   │     │          │   │           │   │_out()      │
 └──────┬───────┘     └────▲─────┘   └─────▲─────┘   └────▲───────┘
        │                  │               │               │
   k_sem_give()       led_toggle()    heartbeat       uart_send
        │                  │               │           _report()
 ┌──────▼───────┐    ┌────┴─────┐   ┌─────┴───────┐       │
 │   Button     │    │  Worker  │   │   Status    │───────┘
 │   Thread     │    │  Thread  │   │   Thread    │
 │  (prio 2)    │    │  (prio 3)│   │   (prio 5)  │
 └──────┬───────┘    └────▲─────┘   └─────▲───────┘
        │                 │               │
   k_msgq_put()      k_msgq_get()   k_timer_status
        │                 │           _sync()
 ┌──────▼─────────────────┴───┐   ┌───────┴───────┐
 │       sensor_msgq          │   │  status_timer  │
 │   (10-deep ring buffer)    │   │  (5s period)   │
 └────────────────────────────┘   └────────────────┘
```

> For detailed Mermaid diagrams (architecture, sequence, and dependency), see **[DIAGRAMS.md](DIAGRAMS.md)**.

---

## Thread Model

| Thread           | Priority | Stack  | Role                                    | Wake Source       |
|------------------|----------|--------|-----------------------------------------|-------------------|
| Button Handler   | 2        | 1024 B | Debounce + count + post to queue        | `button_sem`      |
| Worker           | 3        | 1024 B | Process messages + toggle LED           | `sensor_msgq`     |
| Status Reporter  | 5        | 1536 B | Periodic UART report + heartbeat LED    | `status_timer`    |

**Priority scheme**: Lower number = higher priority. All threads are preemptive. The button handler has the highest priority because user input responsiveness is the primary UX requirement. The status reporter is lowest because it's informational only.

**Scheduling**: Zephyr's scheduler is priority-based with optional round-robin time-slicing (enabled via `CONFIG_TIMESLICE_SIZE=10` for same-priority threads). A thread only runs when it is the highest-priority ready thread.

---

## RTOS Primitives Used

| Primitive     | Object          | Purpose                                          |
|---------------|-----------------|--------------------------------------------------|
| `k_sem`       | `button_sem`    | ISR → thread signaling (binary semaphore)        |
| `k_mutex`     | `data_mutex`    | Protects `button_press_count` (priority inherit.) |
| `k_msgq`      | `sensor_msgq`   | Thread-to-thread message passing (10 slots)      |
| `k_timer`     | `status_timer`  | Periodic wake-up for status reporting            |
| `k_thread`    | 3 app threads   | Concurrent execution contexts                    |

---

## Module Descriptions

### `src/main.c`
Application entry point. Initializes all modules in dependency order (IPC → UART → GPIO → Scheduler), then returns. The main thread terminates after init — work continues in the spawned threads.

### `src/gpio_module.c` / `.h`
Owns all GPIO hardware: LED0, LED1, Button0. Registers the button ISR callback, which gives `button_sem`. Contains the button handler thread that debounces presses and posts messages to the queue.

### `src/uart_module.c` / `.h`
UART driver abstraction. Provides `uart_send_string()` and `uart_send_report()` using polling-mode output. Uses a mutex to prevent interleaved output from concurrent callers.

### `src/ipc_module.c` / `.h`
Defines and manages all shared kernel objects (`button_sem`, `data_mutex`, `sensor_msgq`, `button_press_count`). Contains the worker thread that consumes messages from the queue and toggles LED0.

### `src/scheduler_module.c` / `.h`
Creates all application threads via `k_thread_create()` and starts the periodic `status_timer`. Contains the status reporter thread that outputs system metrics over UART and blinks LED1.

### `include/common.h`
Shared constants (stack sizes, priorities, queue config), the `sensor_msg` struct, and `extern` declarations for kernel objects.

### `boards/nrf52840dk_nrf52840.overlay`
Device tree overlay adding application-specific aliases (`myled0`, `mybutton0`, `myuart`) for hardware-independent code.

---

## Project Structure

```
zephyr-rtos-multithread-demo/
├── boards/
│   └── nrf52840dk_nrf52840.overlay   # Devicetree overlay (pin aliases)
├── include/
│   └── common.h                      # Shared types, constants, externs
├── src/
│   ├── main.c                        # Entry point & init orchestration
│   ├── gpio_module.c                 # LED/button control + ISR
│   ├── gpio_module.h
│   ├── ipc_module.c                  # Kernel objects + worker thread
│   ├── ipc_module.h
│   ├── uart_module.c                 # UART communication
│   ├── uart_module.h
│   ├── scheduler_module.c            # Thread creation + timers
│   └── scheduler_module.h
├── CMakeLists.txt                    # Zephyr build configuration
├── prj.conf                          # Kconfig settings
├── DIAGRAMS.md                       # Mermaid architecture & sequence diagrams
├── LICENSE                           # Apache 2.0
└── README.md
```

---

## Build & Flash Instructions

### Prerequisites

- [Zephyr SDK](https://docs.zephyrproject.org/latest/develop/getting_started/index.html) installed
- `west` build tool configured
- nRF52840 DK connected via USB

### Build

```bash
west build -b nrf52840dk/nrf52840 -p always
```

The `-p always` flag performs a pristine build (cleans previous artifacts). Omit on subsequent builds for faster incremental compilation.

### Flash

```bash
west flash
```

This uses the J-Link debugger on the DK to program the flash. Ensure only one DK is connected, or specify the serial number with `--snr <serial>`.

### Monitor UART Output

Connect to the J-Link virtual COM port at **115200 baud, 8N1**:

```bash
# Linux/macOS
minicom -D /dev/ttyACM0 -b 115200

# Windows (find COM port in Device Manager)
python -m serial.tools.miniterm COM3 115200

# Alternative — Segger RTT (no UART cable needed)
JLinkRTTViewer
```

---

## Expected Output

```
*** Booting Zephyr OS build v3.x.x ***
[00:00:00.001,000] <inf> main: ================================================
[00:00:00.001,000] <inf> main:   Zephyr RTOS Multi-Thread Demo
[00:00:00.001,000] <inf> main:   Board: nrf52840dk/nrf52840
[00:00:00.001,000] <inf> main: ================================================
[00:00:00.002,000] <inf> ipc_module: IPC module initialized
[00:00:00.002,000] <inf> uart_module: UART module initialized
[00:00:00.003,000] <inf> gpio_module: GPIO module initialized
[00:00:00.004,000] <inf> scheduler_module: Creating application threads...
[00:00:00.005,000] <inf> main: All modules initialized — system running

========== SYSTEM STATUS ==========
 Uptime       : 5001 ms
 Button presses: 0
 Queue usage   : 0 / 10
====================================

[Press Button 0]
[00:00:07.234,000] <inf> gpio_module: Button pressed! Count: 1
[00:00:07.235,000] <inf> ipc_module: Worker: processing button press #1 (latency: 1 ms)
```

---

## Real-World Relevance

This project's patterns appear in nearly every embedded product:

| This Demo                          | Real-World Equivalent                                    |
|------------------------------------|----------------------------------------------------------|
| Button ISR → semaphore → thread    | Sensor interrupt → DMA complete → processing thread      |
| Message queue (producer-consumer)  | CAN bus RX → command parser → actuator controller        |
| Mutex-protected shared counter     | Multi-sensor fusion with shared state                    |
| Periodic status timer              | Watchdog feeding, telemetry reporting, health monitoring  |
| UART output                        | Debug console, Modbus RTU, GPS NMEA parsing              |
| Deferred interrupt processing      | Any high-frequency interrupt (ADC, encoder, network)     |

### Key Design Decisions

1. **Semaphore for ISR signaling** (not message queue): The ISR must be minimal. `k_sem_give()` is a single atomic operation. Constructing and enqueueing a message in an ISR is heavier and risks stack overflow.

2. **Mutex for shared data** (not atomic): While `atomic_inc()` works for a single counter, the mutex pattern scales to protecting multiple related fields (e.g., count + timestamp + state).

3. **Static allocation throughout**: No `k_malloc()` anywhere. All stacks, queues, and kernel objects are statically sized. This eliminates heap fragmentation — a common failure mode in long-running embedded systems.

4. **Deferred logging**: `CONFIG_LOG_MODE_DEFERRED` ensures `LOG_INF()` in any context (even ISR-adjacent code) just enqueues a message. The log processing thread handles formatting and output, preventing timing disruption.

---

## Porting to Another Board

1. Create a new overlay file: `boards/<your_board>.overlay`
2. Map `myled0`, `myled1`, `mybutton0`, `myuart` aliases to your board's nodes
3. Build with: `west build -b <your_board> -p always`

No C code changes required — that's the power of devicetree abstraction.

---

## Diagrams

Detailed Mermaid diagrams are available in **[DIAGRAMS.md](DIAGRAMS.md)**, including:

- **Architecture Diagram** — Full system view with hardware, threads, IPC, and modules
- **Boot & Initialization Sequence** — Startup flow from reset to thread execution
- **Button Press Event Flow** — Complete ISR → thread → queue → worker pipeline
- **Periodic Status Report** — Timer-driven monitoring cycle
- **Module Dependency Diagram** — How source modules and Zephyr kernel services connect

All diagrams render natively on GitHub (Mermaid support).

---

## License

This project is licensed under the Apache License 2.0 — see the [LICENSE](LICENSE) file for details.

```
SPDX-License-Identifier: Apache-2.0
```
