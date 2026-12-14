#ifndef ISOTP_H
#define ISOTP_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "can_hal.h"

#define ISOTP_MAX_PAYLOAD 256
#define ISOTP_PAD_BYTE    0xAA

typedef void (*isotp_rx_cb_t)(const uint8_t *data, uint16_t len, void *ctx);

typedef enum {
    ISOTP_IDLE = 0,
    ISOTP_WAIT_FC,
    ISOTP_RX_ACTIVE
} isotp_state_t;

typedef struct {
    uint32_t tx_id;
    uint32_t rx_id;
    isotp_rx_cb_t on_rx_complete;
    void *user_ctx;

    isotp_state_t tx_state;
    uint8_t  tx_buf[ISOTP_MAX_PAYLOAD];
    uint16_t tx_len;
    uint16_t tx_offset;
    uint8_t  tx_sn;

    isotp_state_t rx_state;
    uint8_t  rx_buf[ISOTP_MAX_PAYLOAD];
    uint16_t rx_len;
    uint16_t rx_offset;
    uint8_t  rx_next_sn;
} isotp_link_t;

void      isotp_init(isotp_link_t *link, uint32_t tx_id, uint32_t rx_id, isotp_rx_cb_t cb, void *ctx);
esp_err_t isotp_send(isotp_link_t *link, const uint8_t *data, uint16_t len);
void      isotp_on_can_rx(isotp_link_t *link, const can_frame_t *frame);

#endif
