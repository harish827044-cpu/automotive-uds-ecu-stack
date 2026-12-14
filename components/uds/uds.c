#include <string.h>
#include "uds.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"

static const char *TAG = "UDS_SRV";

#define UDS_NVS_NS            "uds_nvm"
#define UDS_S3_TIMEOUT_MS     5000
#define UDS_MAX_SEC_ATTEMPTS  3

#define NRC_SERVICE_NOT_SUPPORTED          0x11
#define NRC_SUBFUNCTION_NOT_SUPPORTED      0x12
#define NRC_INCORRECT_MSG_LENGTH           0x13
#define NRC_CONDITIONS_NOT_CORRECT         0x22
#define NRC_REQUEST_SEQUENCE_ERROR         0x24
#define NRC_REQUEST_OUT_OF_RANGE           0x31
#define NRC_SECURITY_ACCESS_DENIED         0x33
#define NRC_INVALID_KEY                    0x35
#define NRC_EXCEEDED_ATTEMPTS              0x36
#define NRC_SUBFN_NOT_SUPPORTED_IN_SESSION 0x7E

typedef struct {
    uint8_t   count;
    uds_dtc_t list[UDS_MAX_DTCS];
} uds_dtc_store_t;

static uint8_t         s_session = 0x01;
static bool            s_sec_unlocked = false;
static bool            s_seed_valid = false;
static uint32_t        s_active_seed = 0;
static uint8_t         s_sec_attempts = 0;
static int64_t         s_last_activity_ms = 0;

static uint8_t         s_prog_date[4] = {0x20, 0x26, 0x01, 0x01};
static uds_dtc_store_t s_dtc_store = {0};

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static uint32_t compute_expected_key(uint32_t seed)
{
    uint32_t x = seed ^ 0xA5C35A3CU;
    x = (x << 5) | (x >> 27);
    return x + 0x13572468U;
}

static bool build_nrc(uint8_t sid, uint8_t nrc, uint8_t *resp, uint16_t *resp_len)
{
    resp[0] = 0x7F;
    resp[1] = sid;
    resp[2] = nrc;
    *resp_len = 3;
    return true;
}

static esp_err_t nvm_save_prog_date(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(UDS_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "prog_date", s_prog_date, sizeof(s_prog_date));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static esp_err_t nvm_save_dtcs(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(UDS_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "dtcs", &s_dtc_store, sizeof(s_dtc_store));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t uds_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;

    nvs_handle_t h;
    err = nvs_open(UDS_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    size_t date_len = sizeof(s_prog_date);
    if (nvs_get_blob(h, "prog_date", s_prog_date, &date_len) == ESP_ERR_NVS_NOT_FOUND) {
        nvs_set_blob(h, "prog_date", s_prog_date, sizeof(s_prog_date));
        nvs_commit(h);
        ESP_LOGI(TAG, "NVS init: seeded default Programming Date");
    }

    size_t dtc_len = sizeof(s_dtc_store);
    if (nvs_get_blob(h, "dtcs", &s_dtc_store, &dtc_len) == ESP_ERR_NVS_NOT_FOUND) {
        s_dtc_store.count = 2;
        s_dtc_store.list[0] = (uds_dtc_t){ .code = {0x01, 0x15, 0x17}, .status = 0x09 };
        s_dtc_store.list[1] = (uds_dtc_t){ .code = {0xC1, 0x00, 0x87}, .status = 0x09 };
        nvs_set_blob(h, "dtcs", &s_dtc_store, sizeof(s_dtc_store));
        nvs_commit(h);
        ESP_LOGI(TAG, "NVS init: seeded 2 diagnostic DTCs (P011517, U010087)");
    }

    nvs_close(h);
    s_last_activity_ms = now_ms();
    ESP_LOGI(TAG, "UDS Server Ready | NVS DTCs=%u | ProgDate=%02X%02X-%02X-%02X",
             s_dtc_store.count, s_prog_date[0], s_prog_date[1], s_prog_date[2], s_prog_date[3]);
    return ESP_OK;
}

void uds_tick(void)
{
    if (s_session != 0x01 && (now_ms() - s_last_activity_ms) >= UDS_S3_TIMEOUT_MS) {
        ESP_LOGW(TAG, "S3 session timeout -> reverting to Default Session & locking ECU");
        s_session = 0x01;
        s_sec_unlocked = false;
        s_seed_valid = false;
    }
}

bool uds_handle_request(const uint8_t *req, uint16_t req_len,
                        uint8_t *resp, uint16_t *resp_len)
{
    if (!req || req_len == 0 || !resp || !resp_len) return false;

    uint8_t sid = req[0];
    s_last_activity_ms = now_ms();

    switch (sid) {
    case 0x10: {
        if (req_len != 2) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
        uint8_t sub = req[1] & 0x7F;
        bool suppress = (req[1] & 0x80) != 0;

        if (sub == 0x01) {
            s_session = 0x01;
            s_sec_unlocked = false;
            s_seed_valid = false;
        } else if (sub == 0x03) {
            s_session = 0x03;
        } else {
            return build_nrc(sid, NRC_SUBFUNCTION_NOT_SUPPORTED, resp, resp_len);
        }

        resp[0] = 0x50;
        resp[1] = sub;
        resp[2] = 0x00;
        resp[3] = 0x32;
        resp[4] = 0x01;
        resp[5] = 0xF4;
        *resp_len = 6;
        return !suppress;
    }

    case 0x3E: {
        if (req_len != 2) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
        uint8_t sub = req[1] & 0x7F;
        bool suppress = (req[1] & 0x80) != 0;
        if (sub != 0x00) return build_nrc(sid, NRC_SUBFUNCTION_NOT_SUPPORTED, resp, resp_len);
        resp[0] = 0x7E;
        resp[1] = 0x00;
        *resp_len = 2;
        return !suppress;
    }

    case 0x27: {
        if (s_session != 0x03) {
            return build_nrc(sid, NRC_SUBFN_NOT_SUPPORTED_IN_SESSION, resp, resp_len);
        }
        if (req_len < 2) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);

        uint8_t sub = req[1];
        if (sub == 0x01) {
            if (req_len != 2) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
            if (s_sec_attempts >= UDS_MAX_SEC_ATTEMPTS) {
                return build_nrc(sid, NRC_EXCEEDED_ATTEMPTS, resp, resp_len);
            }

            uint32_t seed = 0;
            if (!s_sec_unlocked) {
                do {
                    seed = esp_random();
                } while (seed == 0);
                s_active_seed = seed;
                s_seed_valid = true;
            }

            resp[0] = 0x67;
            resp[1] = 0x01;
            resp[2] = (uint8_t)(seed >> 24);
            resp[3] = (uint8_t)(seed >> 16);
            resp[4] = (uint8_t)(seed >> 8);
            resp[5] = (uint8_t)(seed & 0xFF);
            *resp_len = 6;
            return true;
        } else if (sub == 0x02) {
            if (req_len != 6) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
            if (!s_seed_valid) return build_nrc(sid, NRC_REQUEST_SEQUENCE_ERROR, resp, resp_len);

            uint32_t rx_key = ((uint32_t)req[2] << 24) |
                              ((uint32_t)req[3] << 16) |
                              ((uint32_t)req[4] << 8)  |
                              ((uint32_t)req[5]);
            s_seed_valid = false;

            if (rx_key == compute_expected_key(s_active_seed)) {
                s_sec_unlocked = true;
                s_sec_attempts = 0;
                resp[0] = 0x67;
                resp[1] = 0x02;
                *resp_len = 2;
                return true;
            } else {
                s_sec_attempts++;
                uint8_t nrc = (s_sec_attempts >= UDS_MAX_SEC_ATTEMPTS)
                                  ? NRC_EXCEEDED_ATTEMPTS
                                  : NRC_INVALID_KEY;
                return build_nrc(sid, nrc, resp, resp_len);
            }
        }
        return build_nrc(sid, NRC_SUBFUNCTION_NOT_SUPPORTED, resp, resp_len);
    }

    case 0x22: {
        if (req_len != 3) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
        uint16_t did = ((uint16_t)req[1] << 8) | req[2];
        resp[0] = 0x62;
        resp[1] = req[1];
        resp[2] = req[2];

        if (did == 0xF190) {
            const char *vin = "MA1HARISH2026ECU1";
            memcpy(&resp[3], vin, 17);
            *resp_len = 20;
            return true;
        } else if (did == 0xF189) {
            const char *sw = "UDS_ECU_V1.0.0";
            size_t len = strlen(sw);
            memcpy(&resp[3], sw, len);
            *resp_len = (uint16_t)(3 + len);
            return true;
        } else if (did == 0xF199) {
            memcpy(&resp[3], s_prog_date, 4);
            *resp_len = 7;
            return true;
        } else if (did == 0x0101) {
            uint16_t batt_mv = 12650;
            uint16_t rpm = 1450;
            uint8_t coolant_c = 84;
            resp[3] = (uint8_t)(batt_mv >> 8);
            resp[4] = (uint8_t)(batt_mv & 0xFF);
            resp[5] = (uint8_t)(rpm >> 8);
            resp[6] = (uint8_t)(rpm & 0xFF);
            resp[7] = coolant_c;
            *resp_len = 8;
            return true;
        }
        return build_nrc(sid, NRC_REQUEST_OUT_OF_RANGE, resp, resp_len);
    }

    case 0x2E: {
        if (req_len < 4) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
        if (!s_sec_unlocked) return build_nrc(sid, NRC_SECURITY_ACCESS_DENIED, resp, resp_len);

        uint16_t did = ((uint16_t)req[1] << 8) | req[2];
        if (did == 0xF199) {
            if (req_len != 7) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
            memcpy(s_prog_date, &req[3], 4);
            if (nvm_save_prog_date() != ESP_OK) {
                return build_nrc(sid, NRC_CONDITIONS_NOT_CORRECT, resp, resp_len);
            }
            resp[0] = 0x6E;
            resp[1] = req[1];
            resp[2] = req[2];
            *resp_len = 3;
            return true;
        }
        return build_nrc(sid, NRC_REQUEST_OUT_OF_RANGE, resp, resp_len);
    }

    case 0x19: {
        if (req_len != 3) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
        uint8_t sub = req[1];
        uint8_t mask = req[2];

        if (sub == 0x01) {
            uint16_t match_cnt = 0;
            for (uint8_t i = 0; i < s_dtc_store.count; i++) {
                if ((s_dtc_store.list[i].status & mask) != 0) match_cnt++;
            }
            resp[0] = 0x59;
            resp[1] = 0x01;
            resp[2] = 0x09;
            resp[3] = 0x01;
            resp[4] = (uint8_t)(match_cnt >> 8);
            resp[5] = (uint8_t)(match_cnt & 0xFF);
            *resp_len = 6;
            return true;
        } else if (sub == 0x02) {
            uint16_t pos = 0;
            resp[pos++] = 0x59;
            resp[pos++] = 0x02;
            resp[pos++] = 0x09;
            for (uint8_t i = 0; i < s_dtc_store.count; i++) {
                if ((s_dtc_store.list[i].status & mask) != 0) {
                    resp[pos++] = s_dtc_store.list[i].code[0];
                    resp[pos++] = s_dtc_store.list[i].code[1];
                    resp[pos++] = s_dtc_store.list[i].code[2];
                    resp[pos++] = s_dtc_store.list[i].status;
                }
            }
            *resp_len = pos;
            return true;
        }
        return build_nrc(sid, NRC_SUBFUNCTION_NOT_SUPPORTED, resp, resp_len);
    }

    case 0x14: {
        if (req_len != 4) return build_nrc(sid, NRC_INCORRECT_MSG_LENGTH, resp, resp_len);
        if (req[1] != 0xFF || req[2] != 0xFF || req[3] != 0xFF) {
            return build_nrc(sid, NRC_REQUEST_OUT_OF_RANGE, resp, resp_len);
        }
        s_dtc_store.count = 0;
        memset(s_dtc_store.list, 0, sizeof(s_dtc_store.list));
        nvm_save_dtcs();
        resp[0] = 0x54;
        *resp_len = 1;
        return true;
    }

    default:
        return build_nrc(sid, NRC_SERVICE_NOT_SUPPORTED, resp, resp_len);
    }
}
