/* ESP32-S3 当 USB 主机，对着插进来的安卓手机跑最小 ADB：
 *   枚举 -> 找 ADB 接口(FF/42/01) 的两个 bulk 端点 -> CNXN -> AUTH 签名/RSA公钥
 *   -> OPEN("shell:setprop service.adb.tcp.port 5555; stop adbd; start adbd")
 *
 * 这就是电脑上 `adb tcpip 5555` 干的事。手机第一次会弹“允许 USB 调试吗”，
 * 点一次允许，之后同一台手机插上来都不再问。
 */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_rom_crc.h"
#include "usb/usb_host.h"
#include "adb_key.h"
#include "stripe.h"
#include "adb_host.h"

static const char *TAG = "ADBOTG";

/* ---------------- ADB 协议常量 ---------------- */
#define ADB_CNXN 0x4e584e43u
#define ADB_AUTH 0x48545541u
#define ADB_OPEN 0x4e45504fu
#define ADB_OKAY 0x59414b4fu
#define ADB_WRTE 0x45545257u
#define ADB_CLSE 0x45534c43u

#define AUTH_TOKEN        1
#define AUTH_SIGNATURE    2
#define AUTH_RSAPUBLICKEY 3

#define ADB_VERSION 0x01000000u
#define ADB_MAXDATA (256u * 1024u)

/* ---------------- USB 侧状态 ---------------- */
static usb_host_client_handle_t s_client = NULL;
static QueueHandle_t s_dev_q = NULL;
static SemaphoreHandle_t s_xfer_done = NULL;
static volatile bool s_done = false;

static void client_event_cb(const usb_host_client_event_msg_t *msg, void *arg)
{
    (void)arg;
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        uint8_t addr = msg->new_dev.address;
        xQueueSend(s_dev_q, &addr, 0);
    }
}

static void xfer_cb(usb_transfer_t *t)
{
    xSemaphoreGive((SemaphoreHandle_t)t->context);
}

/* 一次 bulk 传输；is_in=true 收，false 发 */
static esp_err_t bulk_once(usb_device_handle_t dev, uint8_t ep, uint8_t *buf,
                           size_t *len, int timeout_ms, bool is_in)
{
    usb_transfer_t *t = NULL;
    size_t want = *len ? *len : 8;
    if (usb_host_transfer_alloc(want, 0, &t) != ESP_OK) return ESP_FAIL;
    t->device_handle = dev;
    t->bEndpointAddress = ep;
    t->callback = xfer_cb;
    t->context = s_xfer_done;
    t->timeout_ms = timeout_ms;
    if (is_in) {
        t->num_bytes = want;
    } else {
        memcpy(t->data_buffer, buf, *len);
        t->num_bytes = *len;
    }
    xSemaphoreTake(s_xfer_done, 0);
    esp_err_t err = usb_host_transfer_submit(t);
    if (err != ESP_OK) {
        usb_host_transfer_free(t);
        return err;
    }
    if (xSemaphoreTake(s_xfer_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        usb_host_transfer_free(t);
        return ESP_ERR_TIMEOUT;
    }
    if (t->status != USB_TRANSFER_STATUS_COMPLETED) {
        usb_host_transfer_free(t);
        return ESP_FAIL;
    }
    if (is_in) *len = t->actual_num_bytes;
    usb_host_transfer_free(t);
    return ESP_OK;
}

/* ---------------- ADB 帧 ---------------- */
static uint8_t s_ep_in, s_ep_out;
static usb_device_handle_t s_dev;

static bool adb_send(uint32_t cmd, uint32_t a0, uint32_t a1, const void *data, uint32_t len)
{
    static uint8_t frame[24 + 4096];
    if (len > 4096) return false;
    uint32_t crc = len ? esp_rom_crc32_le(0, (const uint8_t *)data, len) : 0;
    uint32_t h[6] = { cmd, a0, a1, len, crc, cmd ^ 0xFFFFFFFFu };
    memcpy(frame, h, 24);
    if (len && data) memcpy(frame + 24, data, len);
    size_t n = 24 + len;
    if (bulk_once(s_dev, s_ep_out, frame, &n, 3000, false) != ESP_OK) return false;
    return n == 24 + len;
}

static uint8_t s_rx[24 + 4096];

static bool adb_recv(uint32_t *cmd, uint32_t *a0, uint32_t *a1, uint8_t *payload, uint32_t *plen)
{
    size_t n = 24;
    if (bulk_once(s_dev, s_ep_in, s_rx, &n, 3000, true) != ESP_OK || n < 24) return false;
    uint32_t h[6];
    memcpy(h, s_rx, 24);
    *cmd = h[0]; *a0 = h[1]; *a1 = h[2];
    uint32_t len = h[3];
    if (len > 4096) len = 4096;
    uint32_t got = n - 24;
    while (got < len) {
        size_t more = len - got;
        if (bulk_once(s_dev, s_ep_in, s_rx + 24 + got, &more, 3000, true) != ESP_OK || more == 0) break;
        got += more;
    }
    if (payload) memcpy(payload, s_rx + 24, got);
    if (plen) *plen = got;
    return true;
}

static const char *CMP_SETPROP =
    "shell:setprop service.adb.tcp.port 5555; stop adbd; start adbd";

static bool adb_talk(void)
{
    /* 1) CNXN */
    char banner[64];
    snprintf(banner, sizeof(banner), "host::features=shell_v2,cmd,stat_v2");
    if (!adb_send(ADB_CNXN, ADB_VERSION, ADB_MAXDATA, banner, strlen(banner) + 1)) {
        ESP_LOGE(TAG, "发 CNXN 失败");
        return false;
    }

    bool sent_sig = false, sent_pub = false, connected = false;
    static uint8_t pl[4096];

    /* 2) 握手：AUTH token -> 签名 / 公钥 */
    for (int i = 0; i < 12; i++) {
        uint32_t cmd, a0, a1, plen = 0;
        if (!adb_recv(&cmd, &a0, &a1, pl, &plen)) {
            ESP_LOGW(TAG, "握手中收包失败 (第 %d 次)", i + 1);
            continue;
        }
        if (cmd == ADB_CNXN) {
            connected = true;
            break;
        }
        if (cmd == ADB_AUTH && a0 == AUTH_TOKEN) {
            if (!sent_sig && plen >= 20) {
                uint8_t sig[256];
                if (!adbkey_sign(pl, sig)) return false;
                adb_send(ADB_AUTH, AUTH_SIGNATURE, 0, sig, sizeof(sig));
                sent_sig = true;
                ESP_LOGI(TAG, "已用已存密钥签名 (授权过的手机这一刻就通了)");
            } else if (!sent_pub) {
                static char b64[1024];
                size_t n = adbkey_pubkey_b64(b64, sizeof(b64));
                if (n == 0) return false;
                stripe_set(40, 40, 0);
                ESP_LOGW(TAG, "请在手机上点“允许 USB 调试” (指纹 %s)", adbkey_fingerprint());
                adb_send(ADB_AUTH, AUTH_RSAPUBLICKEY, 0, b64, n + 1);
                sent_pub = true;
            } else {
                adb_send(ADB_AUTH, AUTH_SIGNATURE, 0, pl, 0);
            }
            continue;
        }
        /* 其它消息先忽略 */
    }
    if (!connected) {
        ESP_LOGE(TAG, "握手没成功（多半是手机上没点允许）");
        return false;
    }
    ESP_LOGI(TAG, "ADB 已连上");

    /* 3) 开一个 shell，把 adbd 切到 5555 */
    if (!adb_send(ADB_OPEN, 1, 0, CMP_SETPROP, strlen(CMP_SETPROP) + 1)) {
        ESP_LOGE(TAG, "OPEN 失败");
        return false;
    }

    bool ok = false;
    for (int i = 0; i < 20; i++) {
        uint32_t cmd, a0, a1, plen = 0;
        if (!adb_recv(&cmd, &a0, &a1, pl, &plen)) break;
        if (cmd == ADB_OKAY) { ok = true; continue; }
        if (cmd == ADB_WRTE) {
            if (plen) {
                pl[plen < sizeof(pl) ? plen : sizeof(pl) - 1] = 0;
                ESP_LOGI(TAG, "手机回: %s", (char *)pl);
            }
            continue;
        }
        if (cmd == ADB_CLSE) break;
    }
    return ok;
}

/* ---------------- 找 ADB 接口 ---------------- */
static bool find_adb_iface(usb_device_handle_t dev, uint8_t *intf, uint8_t *in, uint8_t *out)
{
    const usb_config_desc_t *cfg = NULL;
    if (usb_host_get_active_config_descriptor(dev, &cfg) != ESP_OK || !cfg) return false;
    const uint8_t *p = (const uint8_t *)cfg;
    int total = cfg->wTotalLength;
    bool in_iface = false;
    *intf = 0xFF; *in = 0; *out = 0;
    for (int i = 0; i + 2 < total;) {
        const usb_standard_desc_t *d = (const usb_standard_desc_t *)(p + i);
        if (d->bLength == 0) break;
        if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t *it = (const usb_intf_desc_t *)d;
            in_iface = (it->bInterfaceClass == 0xFF &&
                        it->bInterfaceSubClass == 0x42 &&
                        it->bInterfaceProtocol == 0x01);
            if (in_iface) { *intf = it->bInterfaceNumber; *in = 0; *out = 0; }
        } else if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT && in_iface) {
            const usb_ep_desc_t *e = (const usb_ep_desc_t *)d;
            if ((e->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_BULK) {
                if (e->bEndpointAddress & 0x80) *in = e->bEndpointAddress;
                else *out = e->bEndpointAddress;
            }
        }
        i += d->bLength;
        if (in_iface && *in && *out) return true;
    }
    return (*intf != 0xFF && *in && *out);
}

/* ---------------- 任务 ---------------- */
static void usb_events_task(void *arg)
{
    (void)arg;
    while (1) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(0, &flags);
        if (s_client) usb_host_client_handle_events(s_client, 10);
    }
}

static void adb_worker_task(void *arg)
{
    (void)arg;
    uint8_t addr = 0;
    while (1) {
        if (xQueueReceive(s_dev_q, &addr, portMAX_DELAY) != pdTRUE) continue;
        ESP_LOGI(TAG, "发现 USB 设备 addr=%d", addr);
        usb_device_handle_t dev = NULL;
        if (usb_host_device_open(s_client, addr, &dev) != ESP_OK || !dev) {
            ESP_LOGW(TAG, "打开设备失败 (可能不是手机 / 不在 ADB 模式)");
            continue;
        }
        uint8_t intf = 0xFF, ep_in = 0, ep_out = 0;
        if (!find_adb_iface(dev, &intf, &ep_in, &ep_out)) {
            ESP_LOGW(TAG, "这个设备没有 ADB 接口（USB 调试没开? 线只有充电?)");
            stripe_set(40, 0, 0);
            usb_host_device_close(s_client, dev);
            continue;
        }
        ESP_LOGI(TAG, "ADB 接口 %d, bulk IN=0x%02x OUT=0x%02x", intf, ep_in, ep_out);
        if (usb_host_interface_claim(s_client, dev, intf, 0) != ESP_OK) {
            ESP_LOGW(TAG, "占接口失败");
            usb_host_device_close(s_client, dev);
            continue;
        }
        for (int retry = 0; retry < 2; retry++) {
            s_dev = dev; s_ep_in = ep_in; s_ep_out = ep_out;
            stripe_set(40, 40, 0);
            if (adb_talk()) {
                stripe_set(0, 40, 0);
                s_done = true;
                ESP_LOGI(TAG, "已把手机的 adbd 切到 TCP 5555");
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        usb_host_interface_release(s_client, dev, intf);
        usb_host_device_close(s_client, dev);
    }
}

bool adb_otg_done(void) { return s_done; }

bool adb_otg_run_once(void)
{
    s_dev_q = xQueueCreate(4, sizeof(uint8_t));
    s_xfer_done = xSemaphoreCreateBinary();
    if (!s_dev_q || !s_xfer_done) return false;

    if (!adbkey_init()) {
        ESP_LOGE(TAG, "密钥初始化失败");
        return false;
    }

    usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    esp_err_t err = usb_host_install(&host_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB Host 安装失败 %s", esp_err_to_name(err));
        return false;
    }

    usb_host_client_config_t client_cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 5,
        .async = { .client_event_callback = client_event_cb, .callback_arg = NULL },
    };
    err = usb_host_client_register(&client_cfg, &s_client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "client 注册失败 %s", esp_err_to_name(err));
        return false;
    }

    xTaskCreate(usb_events_task, "usbev", 4096, NULL, 5, NULL);
    xTaskCreate(adb_worker_task, "adbwrk", 8192, NULL, 4, NULL);

    stripe_set(0, 0, 40);
    ESP_LOGI(TAG, "等手机插上 (USB-C 当主机, 需要 VBUS 5V)");

    for (int i = 0; i < 600 && !s_done; i++) {    /* 最多等 60 秒 */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!s_done) stripe_set(40, 0, 0);
    return s_done;
}
