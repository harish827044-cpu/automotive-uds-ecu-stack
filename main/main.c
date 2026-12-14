#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "can_hal.h"
#include "isotp.h"

static const char *TAG = "ECU_ISOTP";

static isotp_link_t s_ecu_link;
static isotp_link_t s_tester_link;

static void ecu_on_uds_req(const uint8_t *data, uint16_t len, void *ctx)
{
    ESP_LOGI(TAG, "[ECU RX]    Reassembled %u bytes: SID=0x%02X DID=0x%02X%02X",
             len, data[0], len > 1 ? data[1] : 0, len > 2 ? data[2] : 0);

    if (len == 3 && data[0] == 0x22 && data[1] == 0xF1 && data[2] == 0x90) {
        const char *vin = "MA1HARISH2026ECU1";
        uint8_t resp[20];
        resp[0] = 0x62;
        resp[1] = 0xF1;
        resp[2] = 0x90;
        memcpy(&resp[3], vin, 17);
        isotp_send(&s_ecu_link, resp, sizeof(resp));
    }
}

static void tester_on_uds_resp(const uint8_t *data, uint16_t len, void *ctx)
{
    if (len >= 20 && data[0] == 0x62 && data[1] == 0xF1 && data[2] == 0x90) {
        char vin[18] = {0};
        memcpy(vin, &data[3], 17);
        ESP_LOGI(TAG, "[TESTER RX] Multi-Frame OK (%u bytes) -> VIN = %s", len, vin);
    }
}

static void can_rx_task(void *arg)
{
    can_frame_t rx = {0};
    while (1) {
        if (can_hal_receive(&rx, 1000) == ESP_OK) {
            ESP_LOGI(TAG, "[WIRE] ID=0x%03lX [%02X %02X %02X %02X %02X %02X %02X %02X]",
                     (unsigned long)rx.id,
                     rx.data[0], rx.data[1], rx.data[2], rx.data[3],
                     rx.data[4], rx.data[5], rx.data[6], rx.data[7]);
            isotp_on_can_rx(&s_ecu_link, &rx);
            isotp_on_can_rx(&s_tester_link, &rx);
        }
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(can_hal_init(21, 21, 500000, true));

    isotp_init(&s_ecu_link,    0x7E8, 0x7E0, ecu_on_uds_req,     NULL);
    isotp_init(&s_tester_link, 0x7E0, 0x7E8, tester_on_uds_resp, NULL);

    xTaskCreate(can_rx_task, "can_rx_task", 4096, NULL, 5, NULL);

    const uint8_t read_vin_req[3] = {0x22, 0xF1, 0x90};
    while (1) {
        ESP_LOGI(TAG, "--- Sending UDS ReadDataByID (VIN 0xF190) ---");
        isotp_send(&s_tester_link, read_vin_req, sizeof(read_vin_req));
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}
