#ifndef UDS_H
#define UDS_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define UDS_MAX_DTCS 8

typedef struct {
    uint8_t code[3];
    uint8_t status;
} uds_dtc_t;

esp_err_t uds_init(void);
void      uds_tick(void);
bool      uds_handle_request(const uint8_t *req, uint16_t req_len,
                             uint8_t *resp, uint16_t *resp_len);

#endif
