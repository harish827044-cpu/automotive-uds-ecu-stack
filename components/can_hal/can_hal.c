#include <string.h>
#include "can_hal.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "hal/gpio_types.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

static const char *TAG = "CAN_HAL";

static twai_node_handle_t s_node = NULL;
static QueueHandle_t s_rx_queue = NULL;
static volatile uint32_t s_tx_count = 0;
static volatile uint32_t s_rx_count = 0;
static volatile uint32_t s_err_count = 0;

static bool IRAM_ATTR can_rx_done_cb(twai_node_handle_t handle,
                                     const twai_rx_done_event_data_t *edata,
                                     void *user_ctx)
{
    uint8_t buf[8] = {0};
    twai_frame_t rx_frame = {
        .buffer = buf,
        .buffer_len = sizeof(buf),
    };

    if (twai_node_receive_from_isr(handle, &rx_frame) == ESP_OK) {
        can_frame_t msg = {0};
        msg.id = rx_frame.header.id;
        msg.dlc = (rx_frame.header.dlc <= 8) ? rx_frame.header.dlc : 8;
        for (uint8_t i = 0; i < msg.dlc; i++) {
            msg.data[i] = buf[i];
        }

        s_rx_count = s_rx_count + 1;
        BaseType_t high_prio_woken = pdFALSE;
        xQueueSendFromISR(s_rx_queue, &msg, &high_prio_woken);
        return (high_prio_woken == pdTRUE);
    }
    return false;
}

static bool IRAM_ATTR can_error_cb(twai_node_handle_t handle,
                                   const twai_error_event_data_t *edata,
                                   void *user_ctx)
{
    s_err_count = s_err_count + 1;
    return false;
}

esp_err_t can_hal_init(int tx_gpio, int rx_gpio, uint32_t bitrate, bool loopback_mode)
{
    s_rx_queue = xQueueCreate(32, sizeof(can_frame_t));
    if (s_rx_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    twai_onchip_node_config_t cfg = {
        .io_cfg.tx = tx_gpio,
        .io_cfg.rx = rx_gpio,
        .io_cfg.quanta_clk_out = GPIO_NUM_NC,
        .io_cfg.bus_off_indicator = GPIO_NUM_NC,
        .bit_timing.bitrate = bitrate,
        .tx_queue_depth = 16,
        .flags.enable_self_test = loopback_mode ? 1 : 0,
        .flags.enable_loopback = loopback_mode ? 1 : 0,
    };

    esp_err_t err = twai_new_node_onchip(&cfg, &s_node);
    if (err != ESP_OK) return err;

    twai_mask_filter_config_t filter_cfg = {
        .id = 0x000,
        .mask = 0x000,
        .is_ext = false,
    };
    err = twai_node_config_mask_filter(s_node, 0, &filter_cfg);
    if (err != ESP_OK) return err;

    twai_event_callbacks_t cbs = {
        .on_rx_done = can_rx_done_cb,
        .on_error = can_error_cb,
    };
    err = twai_node_register_event_callbacks(s_node, &cbs, NULL);
    if (err != ESP_OK) return err;

    err = twai_node_enable(s_node);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "TWAI CAN Ready: %lu bps | TX=GPIO%d RX=GPIO%d | Loopback=%d",
                 (unsigned long)bitrate, tx_gpio, rx_gpio, loopback_mode);
    }
    return err;
}

esp_err_t can_hal_transmit(const can_frame_t *frame, uint32_t timeout_ms)
{
    if (!s_node || !frame || frame->dlc > 8) return ESP_ERR_INVALID_ARG;

    uint8_t tx_buf[8] = {0};
    memcpy(tx_buf, frame->data, frame->dlc);

    twai_frame_t tx_frame = {
        .header.id = frame->id,
        .header.ide = false,
        .header.rtr = false,
        .header.dlc = frame->dlc,
        .buffer = tx_buf,
        .buffer_len = frame->dlc,
    };

    esp_err_t err = twai_node_transmit(s_node, &tx_frame, timeout_ms);
    if (err != ESP_OK) return err;

    err = twai_node_transmit_wait_all_done(s_node, timeout_ms);
    if (err == ESP_OK) {
        s_tx_count = s_tx_count + 1;
    }
    return err;
}

esp_err_t can_hal_receive(can_frame_t *frame, uint32_t timeout_ms)
{
    if (!s_rx_queue || !frame) return ESP_ERR_INVALID_ARG;
    return (xQueueReceive(s_rx_queue, frame, pdMS_TO_TICKS(timeout_ms)) == pdTRUE)
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

void can_hal_get_stats(uint32_t *tx_count, uint32_t *rx_count, uint32_t *err_count)
{
    if (tx_count)  *tx_count  = s_tx_count;
    if (rx_count)  *rx_count  = s_rx_count;
    if (err_count) *err_count = s_err_count;
}
