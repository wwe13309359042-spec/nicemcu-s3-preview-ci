/* 板载 WS2812 (GPIO42) 当状态灯, 用 RMT bytes encoder 发, 不依赖额外组件 */
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "stripe.h"

#define WS_GPIO  GPIO_NUM_42
#define WS_RES_HZ (10 * 1000 * 1000)   /* 10MHz -> 1 tick = 0.1us */

static rmt_channel_handle_t s_chan = NULL;
static rmt_encoder_handle_t s_enc = NULL;
static const char *TAG = "STRIPE";

void stripe_init(void)
{
    rmt_tx_channel_config_t cfg = {
        .gpio_num = WS_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = WS_RES_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
    };
    if (rmt_new_tx_channel(&cfg, &s_chan) != ESP_OK) {
        ESP_LOGW(TAG, "RMT 通道建立失败, 状态灯不可用");
        s_chan = NULL;
        return;
    }
    rmt_bytes_encoder_config_t be = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },  /* 0.3us 高 / 0.9us 低 */
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },  /* 0.9us 高 / 0.3us 低 */
        .flags.msb_first = 1,
    };
    if (rmt_new_bytes_encoder(&be, &s_enc) != ESP_OK) {
        ESP_LOGW(TAG, "编码器建立失败");
        s_chan = NULL;
        return;
    }
    rmt_enable(s_chan);
}

void stripe_set(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_chan || !s_enc) return;
    uint8_t grb[3] = { g, r, b };          /* WS2812 是 GRB 顺序 */
    rmt_transmit_config_t tc = { .loop_count = 0 };
    rmt_transmit(s_chan, s_enc, grb, sizeof(grb), &tc);
    rmt_tx_wait_all_done(s_chan, 100);
}
