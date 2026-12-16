#pragma once
#include <stdint.h>

/* 板载 WS2812 (GPIO42) 当状态灯：
 *   蓝 = 等手机插上    黄 = 握手/等你在手机上点“允许”    绿 = 已开启 5555    红 = 出错
 */
void stripe_init(void);
void stripe_set(uint8_t r, uint8_t g, uint8_t b);
