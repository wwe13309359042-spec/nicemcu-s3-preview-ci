/* ADB RSA-2048 密钥：生成、持久化、签名、导出 Android 公钥格式
 *
 * 生成一次存进 NVS，之后一直复用 —— 同一台手机只会在第一次插上时弹
 * “允许 USB 调试吗”，点了允许以后就不弹了。
 */
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_random.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "mbedtls/rsa.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/md.h"
#include "mbedtls/md5.h"
#include "mbedtls/base64.h"
#include "mbedtls/bignum.h"
#include "adb_key.h"

static const char *TAG = "ADBKEY";
#define NVS_NS   "adbkey"
#define KEY_BLOB "k"          /* n|p|q|d 各 256 字节, 共 1024 */
#define KEY_LEN  (256 * 4)

static mbedtls_rsa_context s_rsa;
static bool s_ready = false;
static char s_fp[24] = "";

static mbedtls_entropy_context s_entropy;
static mbedtls_ctr_drbg_context s_drbg;

static bool rng_setup(void)
{
    static bool done = false;
    if (done) return true;
    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);
    const char *pers = "adb_otg";
    int ret = mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy,
                                    (const unsigned char *)pers, strlen(pers));
    if (ret != 0) {
        ESP_LOGE(TAG, "ctr_drbg_seed 失败 -0x%04x", -ret);
        return false;
    }
    done = true;
    return true;
}

static bool key_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = 0;
    if (nvs_get_blob(h, KEY_BLOB, NULL, &len) != ESP_OK || len != KEY_LEN) {
        nvs_close(h);
        return false;
    }
    static uint8_t buf[KEY_LEN];
    if (nvs_get_blob(h, KEY_BLOB, buf, &len) != ESP_OK) {
        nvs_close(h);
        return false;
    }
    nvs_close(h);

    mbedtls_mpi N, P, Q, D, E;
    mbedtls_mpi_init(&N); mbedtls_mpi_init(&P); mbedtls_mpi_init(&Q);
    mbedtls_mpi_init(&D); mbedtls_mpi_init(&E);
    int ret = 0;
    ret |= mbedtls_mpi_read_binary(&N, buf + 0 * 256, 256);
    ret |= mbedtls_mpi_read_binary(&P, buf + 1 * 256, 256);
    ret |= mbedtls_mpi_read_binary(&Q, buf + 2 * 256, 256);
    ret |= mbedtls_mpi_read_binary(&D, buf + 3 * 256, 256);
    ret |= mbedtls_mpi_lset(&E, 65537);
    if (ret == 0) {
        mbedtls_rsa_init(&s_rsa);
        ret = mbedtls_rsa_import(&s_rsa, &N, &P, &Q, &D, &E);
        if (ret == 0) ret = mbedtls_rsa_complete(&s_rsa);
    }
    mbedtls_mpi_free(&N); mbedtls_mpi_free(&P); mbedtls_mpi_free(&Q);
    mbedtls_mpi_free(&D); mbedtls_mpi_free(&E);
    if (ret != 0) {
        ESP_LOGE(TAG, "导入已存密钥失败 -0x%04x", -ret);
        return false;
    }
    return true;
}

static bool key_save(void)
{
    mbedtls_mpi N, P, Q, D, E;
    mbedtls_mpi_init(&N); mbedtls_mpi_init(&P); mbedtls_mpi_init(&Q);
    mbedtls_mpi_init(&D); mbedtls_mpi_init(&E);
    static uint8_t buf[KEY_LEN];
    bool ok = false;
    if (mbedtls_rsa_export(&s_rsa, &N, &P, &Q, &D, &E) == 0) {
        ok = mbedtls_mpi_write_binary(&N, buf + 0 * 256, 256) == 0 &&
             mbedtls_mpi_write_binary(&P, buf + 1 * 256, 256) == 0 &&
             mbedtls_mpi_write_binary(&Q, buf + 2 * 256, 256) == 0 &&
             mbedtls_mpi_write_binary(&D, buf + 3 * 256, 256) == 0;
    }
    mbedtls_mpi_free(&N); mbedtls_mpi_free(&P); mbedtls_mpi_free(&Q);
    mbedtls_mpi_free(&D); mbedtls_mpi_free(&E);
    if (!ok) return false;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_blob(h, KEY_BLOB, buf, KEY_LEN);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

static bool key_generate(void)
{
    if (!rng_setup()) return false;
    ESP_LOGW(TAG, "首次启动, 正在生成 RSA-2048 密钥 (几秒)");
    mbedtls_rsa_init(&s_rsa);
    int ret = mbedtls_rsa_gen_key(&s_rsa, mbedtls_ctr_drbg_random, &s_drbg, 2048, 65537);
    if (ret != 0) {
        ESP_LOGE(TAG, "生成密钥失败 -0x%04x", -ret);
        return false;
    }
    if (!key_save()) {
        ESP_LOGW(TAG, "密钥写 NVS 失败, 本次可用但下次会换新 (手机会重新弹窗)");
    }
    return true;
}

bool adbkey_init(void)
{
    if (s_ready) return true;
    if (!key_load()) {
        if (!key_generate()) return false;
    }
    s_ready = true;
    /* 指纹，仅用于显示 */
    uint8_t der[524];
    char b64[1024];
    size_t n = adbkey_pubkey_b64(b64, sizeof(b64));
    (void)n;
    /* 用公钥结构体算 MD5 */
    extern size_t adbkey_pubkey_struct(uint8_t out[524]);
    adbkey_pubkey_struct(der);
    uint8_t md[16];
    mbedtls_md5(der, sizeof(der), md);
    snprintf(s_fp, sizeof(s_fp), "%02X%02X%02X%02X%02X%02X%02X%02X",
             md[0], md[1], md[2], md[3], md[4], md[5], md[6], md[7]);
    ESP_LOGI(TAG, "密钥就绪, 指纹 %s", s_fp);
    return true;
}

bool adbkey_sign(const uint8_t token[20], uint8_t sig[256])
{
    if (!s_ready) return false;
    int ret = mbedtls_rsa_pkcs1_sign(&s_rsa, NULL, NULL, MBEDTLS_MD_SHA1,
                                     20, token, sig);
    if (ret != 0) {
        ESP_LOGE(TAG, "签名失败 -0x%04x", -ret);
        return false;
    }
    return true;
}

/* Android adbd 认的公钥结构（mincrypt RSAPublicKey），524 字节：
 *   u32 len=64 / u32 n0inv / u8 modulus[256] LE / u32 rr[64] LE / u32 exponent
 */
size_t adbkey_pubkey_struct(uint8_t out[524])
{
    static uint8_t cached[524];
    static bool done = false;
    if (done) {
        memcpy(out, cached, 524);
        return 524;
    }

    mbedtls_mpi N, E, R, T, RR;
    mbedtls_mpi_init(&N); mbedtls_mpi_init(&E); mbedtls_mpi_init(&R);
    mbedtls_mpi_init(&T); mbedtls_mpi_init(&RR);

    uint8_t be[256];
    mbedtls_rsa_export(&s_rsa, &N, NULL, NULL, NULL, &E);
    mbedtls_mpi_write_binary(&N, be, 256);

    /* LE 的 modulus */
    for (int i = 0; i < 256; i++) out[8 + i] = be[255 - i];

    /* n0inv = -n^-1 mod 2^32 （用 Newton 迭代求模逆的低 32 位） */
    uint32_t n0 = (uint32_t)out[8] | ((uint32_t)out[9] << 8) |
                  ((uint32_t)out[10] << 16) | ((uint32_t)out[11] << 24);
    uint32_t x = 1;
    for (int i = 0; i < 5; i++) x *= 2u - n0 * x;    /* 收敛到 n^-1 mod 2^32 */
    uint32_t n0inv = (uint32_t)(0u - x);

    /* rr = (2^2048)^2 mod n */
    mbedtls_mpi_lset(&R, 1);
    mbedtls_mpi_shift_l(&R, 2048);
    mbedtls_mpi_mul_mpi(&T, &R, &R);
    mbedtls_mpi_mod_mpi(&RR, &T, &N);
    uint8_t rr_be[256];
    memset(rr_be, 0, sizeof(rr_be));
    mbedtls_mpi_write_binary(&RR, rr_be, 256);
    for (int i = 0; i < 256; i++) out[264 + i] = rr_be[255 - i];

    mbedtls_mpi_free(&N); mbedtls_mpi_free(&E); mbedtls_mpi_free(&R);
    mbedtls_mpi_free(&T); mbedtls_mpi_free(&RR);

    /* 头两个 u32 + 末尾 exponent，全部小端 */
    uint32_t v;
    v = 64;         memcpy(out + 0, &v, 4);
    v = n0inv;      memcpy(out + 4, &v, 4);
    v = 65537;      memcpy(out + 264 + 256, &v, 4);

    memcpy(cached, out, 524);
    done = true;
    return 524;
}

size_t adbkey_pubkey_b64(char *out, size_t out_len)
{
    uint8_t key[524];
    adbkey_pubkey_struct(key);
    /* 518 字节 base64 约 692 字符，留名称 */
    uint8_t raw[560];
    memcpy(raw, key, 524);
    const char *name = " watch@esp32s3";
    size_t nl = strlen(name);
    memcpy(raw + 524, name, nl);
    size_t olen = 0;
    int ret = mbedtls_base64_encode((unsigned char *)out, out_len, &olen, raw, 524 + nl);
    if (ret != 0) {
        if (out_len) out[0] = 0;
        return 0;
    }
    if (olen < out_len) out[olen] = 0;
    return olen;
}

const char *adbkey_fingerprint(void) { return s_fp; }
