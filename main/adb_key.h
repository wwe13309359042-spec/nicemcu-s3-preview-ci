#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ADB 用的 RSA-2048 密钥：首次启动生成并存 NVS，之后一直复用，
 * 这样同一台手机只需要允许一次。 */
bool adbkey_init(void);

/* 用私钥对 20 字节 token 做 SHA1 签名（PSKCS#1 v1.5），sig 需 256 字节 */
bool adbkey_sign(const uint8_t token[20], uint8_t sig[256]);

/* Android adbd 认的公钥格式：mincrypt RSAPublicKey 524 字节 + 空格 + 用户名，
 * base64 之后返回给调用方（末尾不带 \0，调用方自己加）。 */
size_t adbkey_pubkey_b64(char *out, size_t out_len);

/* 公钥指纹（MD5 前 8 字节十六进制），方便和手机上弹出的指纹对照 */
const char *adbkey_fingerprint(void);
