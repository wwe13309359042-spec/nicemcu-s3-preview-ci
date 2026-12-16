/* 独立小工具：ESP32-S3 当 USB 主机，插上安卓手机后自动执行 adb tcpip 5555
 *
 * 不依赖屏幕和手表固件，状态看板载 WS2812：
 *   蓝=等手机   黄=握手(等你在手机上点允许)   绿=已开 5555   红=出错
 * 日志走 UART0 (GPIO43 TX / GPIO44 RX, 115200)。
 *
 * 注意：这个口同时被当 USB 主机用，所以看不到 USB 串口日志，要接 UART0。
 */
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "stripe.h"
#include "adb_host.h"

static const char *TAG = "MAIN";

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    stripe_init();
    stripe_set(0, 0, 0);
    ESP_LOGI(TAG, "==== ESP32-S3 ADB-OTG 小主机 ====");
    ESP_LOGI(TAG, "插上手机 -> 手机上允许 USB 调试 -> 自动 adb tcpip 5555");

    while (1) {
        if (adb_otg_run_once()) {
            ESP_LOGI(TAG, "完成。手机上 adbd 已在 5555 端口，去 Wi-Fi 里连它。");
        } else {
            ESP_LOGW(TAG, "这轮没成功，5 秒后重试");
        }
        stripe_set(0, 0, 0);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
