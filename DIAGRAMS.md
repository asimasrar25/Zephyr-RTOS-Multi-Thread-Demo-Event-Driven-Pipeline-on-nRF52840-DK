# Zephyr RTOS Multi-Thread Demo - Architecture & Sequence Diagrams

## Architecture Diagram

```mermaid
graph TB
    subgraph HW["Hardware Layer (nRF52840 DK)"]
        BTN0["Button0<br/>P0.11"]
        LED0["LED0<br/>P0.13"]
        LED1["LED1<br/>P0.14"]
        UART0["UART0<br/>TX=P0.06 RX=P0.08<br/>115200 baud"]
    end

    subgraph ISR["Interrupt Context"]
        GPIO_ISR["GPIO ISR<br/>(button_callback)<br/>Minimal: k_sem_give() only"]
    end

    subgraph THREADS["Application Threads"]
        BT["Button Handler Thread<br/>Priority 2 | Stack 1024B<br/>Debounce + Count + Enqueue"]
        WT["Worker Thread<br/>Priority 3 | Stack 1024B<br/>Dequeue + Process + Toggle LED"]
        ST["Status Reporter Thread<br/>Priority 5 | Stack 1536B<br/>Periodic Report + Heartbeat"]
    end

    subgraph IPC["IPC Primitives (Static Allocation)"]
        SEM["button_sem<br/>(k_sem, binary)"]
        MSGQ["sensor_msgq<br/>(k_msgq, 10 slots x 13B)"]
        MTX["data_mutex<br/>(k_mutex, priority inheritance)"]
        TMR["status_timer<br/>(k_timer, 5s period)"]
        CNT["button_press_count<br/>(volatile uint32_t)"]
    end

    subgraph MOD["Source Modules"]
        MAIN["main.c<br/>Init orchestrator"]
        GPIO_MOD["gpio_module.c<br/>LED/Button control"]
        IPC_MOD["ipc_module.c<br/>Kernel objects + Worker"]
        UART_MOD["uart_module.c<br/>UART driver"]
        SCHED_MOD["scheduler_module.c<br/>Thread creation + Timers"]
        COMMON["common.h<br/>Shared types & constants"]
    end

    subgraph CFG["Configuration Layer"]
        PRJ["prj.conf<br/>(Kconfig)"]
        DTS["nrf52840dk_nrf52840.overlay<br/>(Devicetree)"]
        CMAKE["CMakeLists.txt<br/>(Build system)"]
    end

    %% Hardware to ISR
    BTN0 -->|"falling edge interrupt"| GPIO_ISR

    %% ISR to IPC
    GPIO_ISR -->|"k_sem_give()"| SEM

    %% Semaphore to Button Thread
    SEM -->|"k_sem_take()<br/>wakes thread"| BT

    %% Button Thread actions
    BT -->|"k_mutex_lock()"| MTX
    MTX ---|"protects"| CNT
    BT -->|"k_msgq_put()<br/>MSG_BUTTON_PRESSED"| MSGQ

    %% Message Queue to Worker
    MSGQ -->|"k_msgq_get()<br/>wakes thread"| WT

    %% Worker Thread actions
    WT -->|"led_toggle()"| LED0

    %% Timer to Status Thread
    TMR -->|"k_timer_status_sync()<br/>wakes thread"| ST

    %% Status Thread actions
    ST -->|"k_mutex_lock()<br/>read count"| MTX
    ST -->|"heartbeat<br/>led1_toggle()"| LED1
    ST -->|"uart_send_report()"| UART0
    ST -->|"k_msgq_put()<br/>MSG_TIMER_TICK"| MSGQ

    %% Module ownership (dotted)
    MAIN -.->|"calls init()"| GPIO_MOD
    MAIN -.->|"calls init()"| IPC_MOD
    MAIN -.->|"calls init()"| UART_MOD
    MAIN -.->|"calls init()"| SCHED_MOD

    GPIO_MOD -.->|"owns"| GPIO_ISR
    GPIO_MOD -.->|"owns"| BT
    IPC_MOD -.->|"owns"| WT
    IPC_MOD -.->|"owns"| SEM
    IPC_MOD -.->|"owns"| MSGQ
    IPC_MOD -.->|"owns"| MTX
    SCHED_MOD -.->|"owns"| ST
    SCHED_MOD -.->|"owns"| TMR

    %% Config feeds build
    PRJ -.->|"enables subsystems"| MOD
    DTS -.->|"defines hardware"| MOD
    CMAKE -.->|"builds"| MOD

    classDef hw fill:#f9d71c,stroke:#333,color:#000
    classDef isr fill:#ff6b6b,stroke:#333,color:#000
    classDef thread fill:#4ecdc4,stroke:#333,color:#000
    classDef ipc fill:#a8e6cf,stroke:#333,color:#000
    classDef mod fill:#95b8d1,stroke:#333,color:#000
    classDef cfg fill:#ddd,stroke:#333,color:#000

    class BTN0,LED0,LED1,UART0 hw
    class GPIO_ISR isr
    class BT,WT,ST thread
    class SEM,MSGQ,MTX,TMR,CNT ipc
    class MAIN,GPIO_MOD,IPC_MOD,UART_MOD,SCHED_MOD,COMMON mod
    class PRJ,DTS,CMAKE cfg
```

---

## Sequence Diagram - Boot & Initialization

```mermaid
sequenceDiagram
    participant K as Zephyr Kernel
    participant M as main()
    participant IPC as ipc_module
    participant UART as uart_module
    participant GPIO as gpio_module
    participant SCHED as scheduler_module

    Note over K: Power-on / Reset
    K->>K: Cortex-M startup code
    K->>K: Clock, MPU, NVIC init
    K->>K: Kernel init (scheduler, idle thread)
    K->>K: Device driver init phases<br/>(PRE_KERNEL_1 -> APPLICATION)
    K->>M: Call main() in thread context

    M->>M: print_banner()

    rect rgb(230, 245, 255)
        Note over M,SCHED: Phase-ordered module initialization
        M->>IPC: ipc_module_init()
        IPC->>IPC: Init button_sem (binary, count=0)
        IPC->>IPC: Init data_mutex
        IPC->>IPC: Define sensor_msgq (10 slots)
        IPC->>IPC: Purge stale messages
        IPC-->>M: OK

        M->>UART: uart_module_init()
        UART->>UART: Get UART device via DT_ALIAS(myuart)
        UART->>UART: Verify device_is_ready()
        UART-->>M: OK

        M->>GPIO: gpio_module_init()
        GPIO->>GPIO: Configure LED0, LED1 as outputs
        GPIO->>GPIO: Configure Button0 as input (pull-up)
        GPIO->>GPIO: Register ISR callback (falling edge)
        GPIO-->>M: OK

        M->>SCHED: scheduler_module_init()
        SCHED->>SCHED: k_thread_create(button_handler, prio=2)
        SCHED->>SCHED: k_thread_create(worker, prio=3)
        SCHED->>SCHED: k_thread_create(status_reporter, prio=5)
        SCHED->>SCHED: k_timer_start(status_timer, 5s, 5s)
        SCHED-->>M: OK
    end

    M->>M: LOG_INF("All modules initialized")
    M->>K: return (main thread terminates)
    Note over K: Scheduler runs application threads
```

---

## Sequence Diagram - Button Press Event Flow

```mermaid
sequenceDiagram
    actor User
    participant HW as Button0 (P0.11)
    participant ISR as GPIO ISR<br/>(IRQ Context)
    participant SEM as button_sem
    participant BT as Button Handler<br/>Thread (prio 2)
    participant MTX as data_mutex
    participant CNT as button_press_count
    participant MQ as sensor_msgq
    participant WT as Worker Thread<br/>(prio 3)
    participant LED as LED0 (P0.13)

    Note over BT: Thread sleeping on k_sem_take()
    Note over WT: Thread sleeping on k_msgq_get()

    User->>HW: Press button
    HW->>ISR: Falling edge interrupt fires

    rect rgb(255, 230, 230)
        Note over ISR: ISR context (minimal work!)
        ISR->>SEM: k_sem_give(&button_sem)
        Note over ISR: Returns immediately
    end

    SEM->>BT: k_sem_take() unblocks<br/>(thread becomes READY)
    Note over BT: Scheduler preempts lower-priority threads

    rect rgb(230, 255, 230)
        Note over BT: Thread context (safe for blocking ops)
        BT->>BT: k_msleep(50) — debounce delay
        BT->>MTX: k_mutex_lock(&data_mutex)
        MTX-->>BT: Lock acquired
        BT->>CNT: button_press_count++
        BT->>BT: local_count = button_press_count
        BT->>MTX: k_mutex_unlock(&data_mutex)
        BT->>BT: Build sensor_msg{<br/>  type: MSG_BUTTON_PRESSED,<br/>  value: local_count,<br/>  timestamp: k_uptime_get_32()<br/>}
        BT->>MQ: k_msgq_put(&sensor_msgq, &msg)
        Note over BT: Loop back to k_sem_take() — sleep
    end

    MQ->>WT: k_msgq_get() unblocks<br/>(thread becomes READY)

    rect rgb(230, 240, 255)
        Note over WT: Worker processes the message
        WT->>WT: Switch on msg.type
        WT->>WT: case MSG_BUTTON_PRESSED:
        WT->>LED: led_toggle() — toggle LED0
        WT->>WT: LOG_INF("processing button press #N")
        Note over WT: Loop back to k_msgq_get() — sleep
    end
```

---

## Sequence Diagram - Periodic Status Report

```mermaid
sequenceDiagram
    participant TMR as status_timer<br/>(5s period)
    participant ST as Status Reporter<br/>Thread (prio 5)
    participant MTX as data_mutex
    participant CNT as button_press_count
    participant MQ as sensor_msgq
    participant LED1 as LED1 (P0.14)
    participant UART as UART0

    Note over ST: Thread sleeping on<br/>k_timer_status_sync()

    TMR->>ST: Timer expires — thread unblocks

    rect rgb(255, 245, 230)
        Note over ST: Status report cycle
        ST->>ST: uptime = k_uptime_get_32()

        ST->>MTX: k_mutex_lock(&data_mutex)
        MTX-->>ST: Lock acquired
        ST->>CNT: Read button_press_count
        ST->>MTX: k_mutex_unlock(&data_mutex)

        ST->>MQ: k_msgq_num_used_get() — check queue depth
        ST->>UART: uart_send_report(uptime, count, queue_depth)
        Note over UART: Formatted output via uart_poll_out()

        ST->>LED1: led1_toggle() — heartbeat blink

        ST->>ST: Build sensor_msg{<br/>  type: MSG_TIMER_TICK,<br/>  value: uptime<br/>}
        ST->>MQ: k_msgq_put(&sensor_msgq, &msg)

        Note over ST: Loop back to<br/>k_timer_status_sync() — sleep
    end

    Note over TMR: Timer auto-restarts (periodic)
```

---

## Module Dependency Diagram

```mermaid
graph LR
    subgraph "Build & Config"
        CMake["CMakeLists.txt"]
        Kconfig["prj.conf<br/>(Kconfig)"]
        DT["*.overlay<br/>(Devicetree)"]
    end

    subgraph "Application Code"
        main["main.c"]
        common["common.h"]
        gpio["gpio_module"]
        uart["uart_module"]
        ipc["ipc_module"]
        sched["scheduler_module"]
    end

    subgraph "Zephyr Kernel"
        zk_thread["k_thread"]
        zk_sem["k_sem"]
        zk_mutex["k_mutex"]
        zk_msgq["k_msgq"]
        zk_timer["k_timer"]
        zk_gpio["GPIO Driver"]
        zk_uart["UART Driver"]
        zk_log["Logging Subsystem"]
    end

    main -->|"init order:<br/>1. IPC<br/>2. UART<br/>3. GPIO<br/>4. Scheduler"| ipc
    main --> uart
    main --> gpio
    main --> sched

    common -.->|"included by all"| main
    common -.-> gpio
    common -.-> uart
    common -.-> ipc
    common -.-> sched

    gpio --> ipc
    sched --> ipc
    sched --> gpio
    sched --> uart

    ipc --> zk_sem
    ipc --> zk_mutex
    ipc --> zk_msgq
    gpio --> zk_gpio
    uart --> zk_uart
    sched --> zk_thread
    sched --> zk_timer

    Kconfig -->|"CONFIG_GPIO=y<br/>CONFIG_SERIAL=y<br/>CONFIG_LOG=y"| zk_gpio
    Kconfig --> zk_uart
    Kconfig --> zk_log
    DT -->|"aliases:<br/>myled0, mybutton0,<br/>myuart"| zk_gpio
    DT --> zk_uart
```
