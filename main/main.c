#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "can_hal.h"
#include "isotp.h"
#include "uds.h"

static const char *TAG = "ECU_TEST";

typedef struct {
    uint16_t len;
    uint8_t  data[ISOTP_MAX_PAYLOAD];
} uds_msg_t;

static isotp_link_t  s_ecu_link;
static isotp_link_t  s_tester_link;
static QueueHandle_t s_tester_rx_q = NULL;

static uint32_t tester_compute_key(uint32_t seed)
{
    uint32_t x = seed ^ 0xA5C35A3CU;
    x = (x << 5) | (x >> 27);
    return x + 0x13572468U;
}

static void ecu_on_uds_req(const uint8_t *data, uint16_t len, void *ctx)
{
    uint8_t resp[ISOTP_MAX_PAYLOAD];
    uint16_t resp_len = 0;
    if (uds_handle_request(data, len, resp, &resp_len) && resp_len > 0) {
        isotp_send(&s_ecu_link, resp, resp_len);
    }
}

static void tester_on_uds_resp(const uint8_t *data, uint16_t len, void *ctx)
{
    uds_msg_t msg = { .len = len };
    memcpy(msg.data, data, len);
    xQueueSend(s_tester_rx_q, &msg, 0);
}

static bool tester_transact(const uint8_t *req, uint16_t req_len, uds_msg_t *resp)
{
    xQueueReset(s_tester_rx_q);
    if (isotp_send(&s_tester_link, req, req_len) != ESP_OK) return false;
    return (xQueueReceive(s_tester_rx_q, resp, pdMS_TO_TICKS(1000)) == pdTRUE);
}

static void can_rx_task(void *arg)
{
    can_frame_t rx = {0};
    while (1) {
        if (can_hal_receive(&rx, 100) == ESP_OK) {
            isotp_on_can_rx(&s_ecu_link, &rx);
            isotp_on_can_rx(&s_tester_link, &rx);
        }
        uds_tick();
    }
}

static void run_uds_verification_suite(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    uds_msg_t r = {0};
    int passed = 0;

    ESP_LOGI(TAG, "========== UDS ISO 14229 VERIFICATION SUITE ==========");

    const uint8_t t1[] = {0x22, 0xF1, 0x90};
    if (tester_transact(t1, sizeof(t1), &r) && r.len == 20 && r.data[0] == 0x62) {
        char vin[18] = {0};
        memcpy(vin, &r.data[3], 17);
        ESP_LOGI(TAG, "[PASS 1/7] Read VIN (Multi-Frame): %s", vin);
        passed++;
    } else {
        ESP_LOGE(TAG, "[FAIL 1/7] Read VIN failed");
    }

    const uint8_t t2[] = {0x2E, 0xF1, 0x99, 0x20, 0x26, 0x12, 0x14};
    if (tester_transact(t2, sizeof(t2), &r) && r.len == 3 && r.data[0] == 0x7F && r.data[2] == 0x33) {
        ESP_LOGI(TAG, "[PASS 2/7] Locked Write Rejected -> NRC 0x33 (SecurityAccessDenied)");
        passed++;
    } else {
        ESP_LOGE(TAG, "[FAIL 2/7] Expected NRC 0x33");
    }

    const uint8_t t3[] = {0x10, 0x03};
    if (tester_transact(t3, sizeof(t3), &r) && r.len == 6 && r.data[0] == 0x50 && r.data[1] == 0x03) {
        ESP_LOGI(TAG, "[PASS 3/7] Switched to Extended Diagnostic Session (0x03)");
        passed++;
    } else {
        ESP_LOGE(TAG, "[FAIL 3/7] Extended Session failed");
    }

    const uint8_t req_seed[] = {0x27, 0x01};
    if (tester_transact(req_seed, sizeof(req_seed), &r) && r.len == 6 && r.data[0] == 0x67) {
        const uint8_t bad_key[] = {0x27, 0x02, 0xDE, 0xAD, 0xBE, 0xEF};
        if (tester_transact(bad_key, sizeof(bad_key), &r) && r.data[0] == 0x7F && r.data[2] == 0x35) {
            ESP_LOGI(TAG, "[PASS 4/7] Wrong Security Key Rejected -> NRC 0x35 (InvalidKey)");
            passed++;
        } else {
            ESP_LOGE(TAG, "[FAIL 4/7] Expected NRC 0x35");
        }
    }

    if (tester_transact(req_seed, sizeof(req_seed), &r) && r.len == 6 && r.data[0] == 0x67) {
        uint32_t seed = ((uint32_t)r.data[2] << 24) | ((uint32_t)r.data[3] << 16) |
                        ((uint32_t)r.data[4] << 8)  | ((uint32_t)r.data[5]);
        uint32_t key = tester_compute_key(seed);
        uint8_t send_key[6] = {
            0x27, 0x02,
            (uint8_t)(key >> 24), (uint8_t)(key >> 16),
            (uint8_t)(key >> 8),  (uint8_t)(key & 0xFF)
        };
        if (tester_transact(send_key, sizeof(send_key), &r) && r.len == 2 && r.data[0] == 0x67 && r.data[1] == 0x02) {
            ESP_LOGI(TAG, "[PASS 5/7] Seed=0x%08lX -> Key=0x%08lX -> ECU Security UNLOCKED",
                     (unsigned long)seed, (unsigned long)key);
            passed++;
        } else {
            ESP_LOGE(TAG, "[FAIL 5/7] Valid Security Unlock failed");
        }
    }

    if (tester_transact(t2, sizeof(t2), &r) && r.len == 3 && r.data[0] == 0x6E) {
        const uint8_t read_date[] = {0x22, 0xF1, 0x99};
        if (tester_transact(read_date, sizeof(read_date), &r) && r.len == 7 &&
            r.data[3] == 0x20 && r.data[4] == 0x26 && r.data[5] == 0x12 && r.data[6] == 0x14) {
            ESP_LOGI(TAG, "[PASS 6/7] WriteDataByID (0xF199) Persisted to NVS Flash: 2026-12-14");
            passed++;
        } else {
            ESP_LOGE(TAG, "[FAIL 6/7] Readback mismatch");
        }
    } else {
        ESP_LOGE(TAG, "[FAIL 6/7] Unlocked Write failed");
    }

    const uint8_t read_dtcs[] = {0x19, 0x02, 0xFF};
    if (tester_transact(read_dtcs, sizeof(read_dtcs), &r) && r.data[0] == 0x59) {
        int dtc_cnt = (r.len >= 3) ? (r.len - 3) / 4 : 0;
        ESP_LOGI(TAG, "[INFO]     NVS Stored DTCs before clear: %d (Resp len=%u bytes)", dtc_cnt, r.len);
        const uint8_t clear_dtcs[] = {0x14, 0xFF, 0xFF, 0xFF};
        const uint8_t count_dtcs[] = {0x19, 0x01, 0xFF};
        if (tester_transact(clear_dtcs, sizeof(clear_dtcs), &r) && r.data[0] == 0x54 &&
            tester_transact(count_dtcs, sizeof(count_dtcs), &r) && r.data[0] == 0x59 &&
            r.data[4] == 0x00 && r.data[5] == 0x00) {
            ESP_LOGI(TAG, "[PASS 7/7] ClearDTC (0x14) -> NVS Fault Memory Cleared (Count=0)");
            passed++;
        } else {
            ESP_LOGE(TAG, "[FAIL 7/7] ClearDTC verification failed");
        }
    }

    ESP_LOGI(TAG, "========== RESULT: %d/7 UDS TESTS PASSED ==========", passed);
    vTaskDelete(NULL);
}

void app_main(void)
{
    ESP_ERROR_CHECK(uds_init());
    ESP_ERROR_CHECK(can_hal_init(21, 21, 500000, true));

    s_tester_rx_q = xQueueCreate(4, sizeof(uds_msg_t));
    isotp_init(&s_ecu_link,    0x7E8, 0x7E0, ecu_on_uds_req,     NULL);
    isotp_init(&s_tester_link, 0x7E0, 0x7E8, tester_on_uds_resp, NULL);

    xTaskCreate(can_rx_task, "can_rx_task", 6144, NULL, 5, NULL);
    xTaskCreate(run_uds_verification_suite, "uds_tester", 6144, NULL, 4, NULL);
}
