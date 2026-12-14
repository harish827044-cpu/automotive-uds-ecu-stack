#ifndef CAN_HAL_H
#define CAN_HAL_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    uint32_t id;
    uint8_t  dlc;
    uint8_t  data[8];
} can_frame_t;

esp_err_t can_hal_init(int tx_gpio, int rx_gpio, uint32_t bitrate, bool loopback_mode);
esp_err_t can_hal_transmit(const can_frame_t *frame, uint32_t timeout_ms);
esp_err_t can_hal_receive(can_frame_t *frame, uint32_t timeout_ms);
void      can_hal_get_stats(uint32_t *tx_count, uint32_t *rx_count, uint32_t *err_count);

#endif
