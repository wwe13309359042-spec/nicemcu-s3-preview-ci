# ESP32-S3 ADB-OTG 小主机

把 ESP32-S3 当 USB 主机用：插上安卓手机，自动执行 `adb tcpip 5555`，
让手机开启无线调试（之后在同一个 Wi-Fi 里 `adb connect <手机IP>:5555`）。

和手表固件完全独立，不共用代码。

## 状态灯（板载 WS2812，GPIO42）
| 颜色 | 含义 |
| --- | --- |
| 蓝 | 等手机插上 |
| 黄 | 正在握手 / 请在手机上点“允许 USB 调试” |
| 绿 | 已成功，adbd 已切到 5555 |
| 红 | 出错（没找到 ADB 接口、握手失败等） |

## 日志
走 UART0：GPIO43(TX) / GPIO44(RX)，115200。Type-C 口被当主占用，看不到 USB 串口日志。

## 硬件前提
- Type-C 口要能对外供 VBUS 5V（主机模式）。只进不出的板子需要飞线或用带供电的 OTG 头。
- 手机开“开发者选项 → USB 调试”，第一次插上会弹授权框，点“允许”。
- 手表/板子自己要有电（电池或另一路供电）。

## 编译
```
idf.py set-target esp32s3
idf.py build
```
产物 `build/nicemcu_adb_otg.bin`（含 bootloader/分区表时用 `idf.py merge-bin`）。
