/*
 * mc_save.c - SD 卡挂载
 *   - TF 卡：SDMMC Slot0，4-bit，IOMUX 默认引脚（CLK=43, CMD=44, D0=39, D1=40, D2=41, D3=42）
 *   - 供电：LDO_VO4（LDO chan 4）+ GPIO45 控制 P-MOS（低电平导通）
 *   - 目录：/sdcard/mcjs_client（客户端文件）、/sdcard/worldsave.json（世界存档）
 */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_default_configs.h"
#include "driver/sdmmc_host.h"
#include "driver/sdmmc_types.h"
#include "driver/gpio.h"
#include "esp_ldo_regulator.h"

#include "mc_save.h"

static const char *TAG = "mc_save";

#define SD_MOUNT_POINT   "/sdcard"

#define SD_PWR_GPIO      45          /* P-MOS 栅极：低电平 → TF_VCC 上电 */
#define SD_LDO_CHAN      4           /* LDO_VO4：SDMMC slot0 IO 电平供电 */

static sdmmc_card_t *s_sdcard = NULL;
static bool s_sd_ready = false;

static void sdcard_power_on(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << SD_PWR_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(SD_PWR_GPIO, 0);     /* P-MOS 低电平导通，TF_VCC 上电 */
    vTaskDelay(pdMS_TO_TICKS(150));

    /* LDO_VO4 → 3.3V（rail 旁路）：SDMMC slot0 信号电平。
       注意不能再用 sd_pwr_ctrl_new_on_chip_ldo，否则可调 LDO 通道被二次
       acquire 会失败；直接 acquire 并设电压。 */
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = SD_LDO_CHAN,
        .voltage_mv = 3300,
        .flags.adjustable = true,
    };
    esp_ldo_channel_handle_t ldo = NULL;
    esp_err_t ret = esp_ldo_acquire_channel(&ldo_cfg, &ldo);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "LDO%d 电压设置失败 (%s)", SD_LDO_CHAN, esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "LDO%d → 3.3V 已设置", SD_LDO_CHAN);
    }
}

bool mc_save_init(void)
{
    if (s_sd_ready) {
        return true;
    }

    sdcard_power_on();

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    /* 注意：esp_hosted（C6 WiFi）已初始化过 SDMMC 主机（slot1 SDIO），
       host init 会被跳过，slot0 共享同一控制器；电压由上面 LDO4 显式设置 */

    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 4;
    slot_config.cd = SDMMC_SLOT_NO_CD;
    slot_config.wp = SDMMC_SLOT_NO_WP;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };

    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_config, &mount_config, &s_sdcard);
    if (ret != ESP_OK) {
        /* 卡上电后需要时间稳定，重试一次 */
        ESP_LOGW(TAG, "首次挂载失败 (%s)，断电重试", esp_err_to_name(ret));
        gpio_set_level(SD_PWR_GPIO, 1);     /* 断电 */
        vTaskDelay(pdMS_TO_TICKS(300));
        gpio_set_level(SD_PWR_GPIO, 0);     /* 重新上电 */
        vTaskDelay(pdMS_TO_TICKS(300));
        ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_config, &mount_config, &s_sdcard);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SD 卡挂载失败 (%s)，不启用存档", esp_err_to_name(ret));
            s_sd_ready = false;
            return false;
        }
    }

    sdmmc_card_print_info(stdout, s_sdcard);
    s_sd_ready = true;
    ESP_LOGI(TAG, "SD 卡初始化成功，容量 %llu MB",
             ((uint64_t)s_sdcard->csd.capacity * s_sdcard->csd.sector_size) / (1024 * 1024));

    /* 确保客户端目录存在 */
    mkdir("/sdcard/mcjs_client", 0755);
    mkdir("/sdcard/mcjs_client/1.8.8", 0755);
    return true;
}

bool mc_save_ready(void)
{
    return s_sd_ready;
}
