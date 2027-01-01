#include "core/hardware/sd_card.h"
#include "core/hardware/board_pins.h"

#include <stdio.h>

#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sd_protocol_defs.h"
#include "sd_protocol_types.h"
#include "sdmmc_cmd.h"

static const char *TAG = "sd_card";

/* SDMMC 引脚（ESP32-S31 / FakePodNano Pro V1，4-bit 模式） */
#define SD_MMC_CLK_PIN BOARD_SD_CLK
#define SD_MMC_CMD_PIN BOARD_SD_CMD
#define SD_MMC_D0_PIN  BOARD_SD_D0
#define SD_MMC_D1_PIN  BOARD_SD_D1
#define SD_MMC_D2_PIN  BOARD_SD_D2
#define SD_MMC_D3_PIN  BOARD_SD_D3

/* 是否已挂载（避免重复调用时二次挂载报错） */
static bool s_mounted = false;
/* 挂载得到的卡句柄（卸载时传给 esp_vfs_fat_sdcard_unmount） */
static sdmmc_card_t *s_card = NULL;
static void *s_dma_bounce = NULL;

esp_err_t sd_card_init(void)
{
    if (s_mounted) {
        return ESP_OK;
    }

    /* SDMMC 主机：S31 默认槽位 0（IOMUX 引脚 20~25），4-bit，40MHz 高速 */
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;   /* 40MHz */
    host.unaligned_multi_block_rw_max_chunk_size = 1;
    void *bounce = heap_caps_malloc(512, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                         MALLOC_CAP_CACHE_ALIGNED);
    if (bounce == NULL) return ESP_ERR_NO_MEM;
    host.dma_aligned_buffer = bounce;

    /* SDMMC 槽位：4-bit 引脚配置（DAT0-3 与 CMD 已有外部 10k 上拉，故不启用内部弱上拉，保持总线特性与硬件一致） */
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 4;
    slot_config.clk = SD_MMC_CLK_PIN;
    slot_config.cmd = SD_MMC_CMD_PIN;
    slot_config.d0 = SD_MMC_D0_PIN;
    slot_config.d1 = SD_MMC_D1_PIN;
    slot_config.d2 = SD_MMC_D2_PIN;
    slot_config.d3 = SD_MMC_D3_PIN;

    /* FAT 挂载配置：不自动格式化（避免误删用户数据） */
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 0,      /* 0 = 按扇区大小自动选择簇大小 */
    };

    sdmmc_card_t *card = NULL;
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_config,
                                            &mount_config, &card);
    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "filesystem mount failed (卡不存在或未格式化为 FAT?)");
        } else {
            ESP_LOGE(TAG, "SD card init failed: %s", esp_err_to_name(ret));
        }
        free(bounce);
        return ret;
    }
    s_card = card;
    s_dma_bounce = bounce;

    s_mounted = true;
    ESP_LOGI(TAG, "SD card mounted at %s", SD_MOUNT_POINT);
    return ESP_OK;
}

bool sd_card_is_mounted(void)
{
    return s_mounted;
}

/* CID 字段做 FNV-1a 64 位散列：厂商/型号/序列号/生产日期都参… */
uint64_t sd_card_get_id(void)
{
    if (!s_mounted || s_card == NULL) {
        return 0;
    }

    uint64_t h = 1469598103934665603ULL;   /* FNV-1a offset basis */
    const uint8_t *p;
    size_t n;

    p = (const uint8_t *)&s_card->cid.mfg_id;
    n = sizeof(s_card->cid.mfg_id);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.oem_id;
    n = sizeof(s_card->cid.oem_id);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    /* name 是定长 8 字节，可能没有 NUL，不能按字符串处理 */
    for (size_t i = 0; i < sizeof(s_card->cid.name); i++) {
        h ^= (uint8_t)s_card->cid.name[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.revision;
    n = sizeof(s_card->cid.revision);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.serial;
    n = sizeof(s_card->cid.serial);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.date;
    n = sizeof(s_card->cid.date);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

esp_err_t sd_card_deinit(void)
{
    if (!s_mounted) {
        return ESP_OK;
    }

    /* 先卸载 FAT（刷新脏缓存与文件句柄），再释放 SDMMC 主机，避免 CMD7 提前取消选中引发超时 */
    esp_err_t ret = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD card unmount failed: %s", esp_err_to_name(ret));
        return ret;
    }
    sdmmc_host_deinit();
    free(s_dma_bounce);
    s_dma_bounce = NULL;
    s_mounted = false;
    s_card = NULL;
    ESP_LOGI(TAG, "SD card unmounted, sdmmc host deinit");
    return ESP_OK;
}
