/**
 * @file pod_config.c
 * @brief Minimal NVS-backed key/value config (namespace "config").
 *
 * Storage layout matches SakuraPod's config_store (namespace "config",
 * i32 for ints/bools, blob for saves), so TH08 saves carry over when the
 * same device is flashed between the main firmware and this standalone one.
 */
#include "core/api/pod_config.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "pod_config";
#define CONFIG_NVS_NS "config"

static nvs_handle_t s_nvs = 0;
static SemaphoreHandle_t s_mux = NULL;

static bool cfg_key_valid(const char *key)
{
    if (key == NULL) {
        return false;
    }
    const size_t n = strlen(key);
    if (n == 0 || n > 15) {
        ESP_LOGE(TAG, "invalid config key \"%s\" (must be 1..15 chars)",
                 key != NULL ? key : "");
        return false;
    }
    return true;
}

void pod_config_init(void)
{
    if (s_nvs != 0) {
        return;
    }
    if (s_mux == NULL) {
        s_mux = xSemaphoreCreateMutex();
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs erase (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s, config stays default",
                 esp_err_to_name(err));
        return;
    }
    err = nvs_open(CONFIG_NVS_NS, NVS_READWRITE, &s_nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(%s) failed: %s, config stays default",
                 CONFIG_NVS_NS, esp_err_to_name(err));
        s_nvs = 0;
    }
}

static void cfg_lock(void)
{
    if (s_mux != NULL) xSemaphoreTake(s_mux, portMAX_DELAY);
}

static void cfg_unlock(void)
{
    if (s_mux != NULL) xSemaphoreGive(s_mux);
}

bool pod_config_has(const char *key)
{
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        return false;
    }
    cfg_lock();
    nvs_type_t type;
    const bool ok = nvs_find_key(s_nvs, key, &type) == ESP_OK;
    cfg_unlock();
    return ok;
}

int32_t pod_config_get_int(const char *key, int32_t def)
{
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        return def;
    }
    cfg_lock();
    int32_t v = def;
    if (nvs_get_i32(s_nvs, key, &v) != ESP_OK) {
        v = def;
    }
    cfg_unlock();
    return v;
}

void pod_config_set_int(const char *key, int32_t value)
{
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        return;
    }
    cfg_lock();
    int32_t old = 0;
    if (nvs_get_i32(s_nvs, key, &old) == ESP_OK && old == value) {
        cfg_unlock();
        return;
    }
    if (nvs_set_i32(s_nvs, key, value) == ESP_OK) {
        nvs_commit(s_nvs);
    }
    cfg_unlock();
}

bool pod_config_get_bool(const char *key, bool def)
{
    return pod_config_get_int(key, def ? 1 : 0) != 0;
}

void pod_config_set_bool(const char *key, bool value)
{
    pod_config_set_int(key, value ? 1 : 0);
}

bool pod_config_get_str(const char *key, char *out, size_t len,
                        const char *def)
{
    if (out == NULL || len == 0) {
        return false;
    }
    out[0] = '\0';
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        if (def != NULL) snprintf(out, len, "%s", def);
        return false;
    }
    cfg_lock();
    size_t need = len;
    esp_err_t err = nvs_get_str(s_nvs, key, out, &need);
    cfg_unlock();
    if (err != ESP_OK) {
        if (def != NULL) snprintf(out, len, "%s", def);
        return false;
    }
    return true;
}

void pod_config_set_str(const char *key, const char *value)
{
    if (s_nvs == 0 || value == NULL || !cfg_key_valid(key)) {
        return;
    }
    cfg_lock();
    if (nvs_set_str(s_nvs, key, value) == ESP_OK) {
        nvs_commit(s_nvs);
    }
    cfg_unlock();
}

esp_err_t pod_config_get_blob(const char *key, void *out, size_t *len)
{
    if (s_nvs == 0 || out == NULL || len == NULL || !cfg_key_valid(key)) {
        return ESP_ERR_INVALID_STATE;
    }
    cfg_lock();
    size_t need = *len;
    const esp_err_t err = nvs_get_blob(s_nvs, key, out, &need);
    cfg_unlock();
    if (err != ESP_OK) {
        return err;
    }
    *len = need;
    return ESP_OK;
}

void pod_config_set_blob(const char *key, const void *data, size_t len)
{
    if (s_nvs == 0 || data == NULL || len == 0 || !cfg_key_valid(key)) {
        return;
    }
    cfg_lock();
    if (nvs_set_blob(s_nvs, key, data, len) == ESP_OK) {
        nvs_commit(s_nvs);
    }
    cfg_unlock();
}

void pod_config_erase(const char *key)
{
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        return;
    }
    cfg_lock();
    if (nvs_erase_key(s_nvs, key) == ESP_OK) {
        nvs_commit(s_nvs);
    }
    cfg_unlock();
}
