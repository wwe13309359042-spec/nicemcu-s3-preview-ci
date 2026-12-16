#pragma once
#include <stdbool.h>

/* 阻塞运行：初始化 USB Host，等手机插上，做 ADB 握手，然后把手机的 adbd
 * 切到 TCP 5555（等价于电脑上执行 adb tcpip 5555）。成功后返回。 */
bool adb_otg_run_once(void);

/* 是否已经成功开过（供主循环判断） */
bool adb_otg_done(void);
