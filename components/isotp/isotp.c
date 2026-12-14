#include <string.h>
#include "isotp.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ISOTP";

static void isotp_send_fc(isotp_link_t *link, uint8_t flow_status, uint8_t block_size, uint8_t st_min_ms)
{
    can_frame_t fc = {
        .id = link->tx_id,
        .dlc = 8,
    };
    memset(fc.data, ISOTP_PAD_BYTE, 8);
    fc.data[0] = (uint8_t)(0x30 | (flow_status & 0x0F));
    fc.data[1] = block_size;
    fc.data[2] = st_min_ms;
    can_hal_transmit(&fc, 100);
}

void isotp_init(isotp_link_t *link, uint32_t tx_id, uint32_t rx_id, isotp_rx_cb_t cb, void *ctx)
{
    memset(link, 0, sizeof(isotp_link_t));
    link->tx_id = tx_id;
    link->rx_id = rx_id;
    link->on_rx_complete = cb;
    link->user_ctx = ctx;
}

esp_err_t isotp_send(isotp_link_t *link, const uint8_t *data, uint16_t len)
{
    if (!link || !data || len == 0 || len > ISOTP_MAX_PAYLOAD) {
        return ESP_ERR_INVALID_ARG;
    }

    can_frame_t frame = {
        .id = link->tx_id,
        .dlc = 8,
    };
    memset(frame.data, ISOTP_PAD_BYTE, 8);

    if (len <= 7) {
        frame.data[0] = (uint8_t)(len & 0x0F);
        memcpy(&frame.data[1], data, len);
        return can_hal_transmit(&frame, 100);
    }

    memcpy(link->tx_buf, data, len);
    link->tx_len = len;
    link->tx_offset = 6;
    link->tx_sn = 1;
    link->tx_state = ISOTP_WAIT_FC;

    frame.data[0] = (uint8_t)(0x10 | ((len >> 8) & 0x0F));
    frame.data[1] = (uint8_t)(len & 0xFF);
    memcpy(&frame.data[2], data, 6);

    return can_hal_transmit(&frame, 100);
}

void isotp_on_can_rx(isotp_link_t *link, const can_frame_t *frame)
{
    if (!link || !frame || frame->id != link->rx_id || frame->dlc < 2) {
        return;
    }

    uint8_t pci_type = (frame->data[0] >> 4) & 0x0F;

    if (pci_type == 0x00) {
        uint16_t sf_len = frame->data[0] & 0x0F;
        if (sf_len > 0 && sf_len <= 7 && link->on_rx_complete) {
            link->on_rx_complete(&frame->data[1], sf_len, link->user_ctx);
        }
    } else if (pci_type == 0x01) {
        uint16_t total_len = (uint16_t)(((frame->data[0] & 0x0F) << 8) | frame->data[1]);
        if (total_len <= 7 || total_len > ISOTP_MAX_PAYLOAD) {
            ESP_LOGW(TAG, "FF length out of range: %u", total_len);
            return;
        }
        memcpy(link->rx_buf, &frame->data[2], 6);
        link->rx_len = total_len;
        link->rx_offset = 6;
        link->rx_next_sn = 1;
        link->rx_state = ISOTP_RX_ACTIVE;
        isotp_send_fc(link, 0x00, 0x00, 5);
    } else if (pci_type == 0x02) {
        if (link->rx_state != ISOTP_RX_ACTIVE) return;
        uint8_t sn = frame->data[0] & 0x0F;
        if (sn != link->rx_next_sn) {
            ESP_LOGE(TAG, "CF sequence mismatch: got %u expected %u", sn, link->rx_next_sn);
            link->rx_state = ISOTP_IDLE;
            return;
        }
        uint16_t rem = link->rx_len - link->rx_offset;
        uint16_t chunk = (rem > 7) ? 7 : rem;
        memcpy(&link->rx_buf[link->rx_offset], &frame->data[1], chunk);
        link->rx_offset += chunk;
        link->rx_next_sn = (link->rx_next_sn + 1) & 0x0F;

        if (link->rx_offset >= link->rx_len) {
            link->rx_state = ISOTP_IDLE;
            if (link->on_rx_complete) {
                link->on_rx_complete(link->rx_buf, link->rx_len, link->user_ctx);
            }
        }
    } else if (pci_type == 0x03) {
        if (link->tx_state != ISOTP_WAIT_FC) return;
        uint8_t fs = frame->data[0] & 0x0F;
        if (fs != 0x00) {
            if (fs == 0x02) link->tx_state = ISOTP_IDLE;
            return;
        }
        uint8_t st_min = frame->data[2];
        if (st_min > 20) st_min = 20;

        while (link->tx_offset < link->tx_len) {
            can_frame_t cf = {
                .id = link->tx_id,
                .dlc = 8,
            };
            memset(cf.data, ISOTP_PAD_BYTE, 8);
            uint16_t rem = link->tx_len - link->tx_offset;
            uint16_t chunk = (rem > 7) ? 7 : rem;

            cf.data[0] = (uint8_t)(0x20 | (link->tx_sn & 0x0F));
            memcpy(&cf.data[1], &link->tx_buf[link->tx_offset], chunk);
            can_hal_transmit(&cf, 100);

            link->tx_offset += chunk;
            link->tx_sn = (link->tx_sn + 1) & 0x0F;
            if (st_min > 0 && link->tx_offset < link->tx_len) {
                vTaskDelay(pdMS_TO_TICKS(st_min));
            }
        }
        link->tx_state = ISOTP_IDLE;
    }
}
