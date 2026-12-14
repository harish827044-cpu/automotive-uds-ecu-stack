# Automotive UDS (ISO 14229) + ISO-TP (ISO 15765-2) ECU Stack

A modular, bare-metal style automotive diagnostic ECU firmware stack written in **Pure C** on **Native ESP-IDF (CMake + FreeRTOS)** using the ESP32 on-chip TWAI (CAN 2.0B) controller at **500 kbps**.

Designed with strict layered separation and zero dynamic memory allocation in the protocol path so upper layers (`isotp`, `uds`) remain chip-agnostic and portable to STM32 / NXP S32K targets.

## Architecture

    +-------------------------------------------------------+
    |   UDS Server (ISO 14229-1) + NVS Flash Persistence    |  components/uds
    +-------------------------------------------------------+
    |   ISO-TP Transport Layer (ISO 15765-2 Multi-Frame)    |  components/isotp
    +-------------------------------------------------------+
    |   Event-Driven TWAI CAN HAL (ISR -> FreeRTOS Queue)   |  components/can_hal
    +-------------------------------------------------------+

## Implemented Capabilities (Milestones 1–3)

* **CAN HAL (`components/can_hal`):** Event-driven `esp_driver_twai` driver at 500 kbps using an `IRAM_ATTR` RX callback feeding a FreeRTOS queue.
* **ISO-TP (`components/isotp`):** Full Single Frame (`0x0`), First Frame (`0x1`), Consecutive Frame (`0x2`), and Flow Control (`0x3`) state machine supporting multi-frame payloads up to 256 bytes over standard 8-byte CAN frames.
* **UDS Server (`components/uds`):**
  * `0x10` **DiagnosticSessionControl:** Default (`0x01`) and Extended (`0x03`) sessions with automatic 5-second S3 timeout and security re-lock.
  * `0x27` **SecurityAccess:** Hardware TRNG 32-bit Seed-Key challenge/response (`NRC 0x35` on invalid key, `NRC 0x36` lockout after 3 failures).
  * `0x22` / `0x2E` **Read/Write DataByIdentifier:** VIN (`0xF190`), SW Version (`0xF189`), Live Telemetry (`0x0101`), and security-gated NVS-persisted Programming Date (`0xF199`, `NRC 0x33` when locked).
  * `0x19` / `0x14` **Read/Clear DTCs:** 3-byte ISO fault codes persisted in ESP32 NVS Flash across power cycles.
  * `0x3E` **TesterPresent:** Session keep-alive with suppress-positive-response support.

## Hardware Verification Result

Verified on ESP32 hardware in 500 kbps TWAI internal loopback (`TX=GPIO21, RX=GPIO21`):

    [PASS 1/7] Read VIN (Multi-Frame): MA1HARISH2026ECU1
    [PASS 2/7] Locked Write Rejected -> NRC 0x33 (SecurityAccessDenied)
    [PASS 3/7] Switched to Extended Diagnostic Session (0x03)
    [PASS 4/7] Wrong Security Key Rejected -> NRC 0x35 (InvalidKey)
    [PASS 5/7] Seed-Key Handshake -> ECU Security UNLOCKED
    [PASS 6/7] WriteDataByID (0xF199) Persisted to NVS Flash: 2026-12-14
    [PASS 7/7] ClearDTC (0x14) -> NVS Fault Memory Cleared (Count=0)
    RESULT: 7/7 UDS TESTS PASSED
    W (6015) UDS_SRV: S3 session timeout -> reverting to Default Session & locking ECU

## Build & Flash

    . ~/esp/esp-idf/export.sh
    idf.py set-target esp32
    idf.py -p /dev/ttyUSB0 build flash monitor

## Roadmap (Milestone 4)
* Host Linux Python UDS Diagnostic CLI over UART-to-CAN bridge + automated `pytest` validation suite.
* 4-layer KiCad ECU PCB integrating `SN65HVD230` CAN transceiver and `PESD1CAN` ESD protection.
