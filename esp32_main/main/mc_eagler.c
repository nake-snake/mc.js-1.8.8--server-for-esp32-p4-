/*
 * mc_eagler.c - EaglercraftX 1.8 握手协议实现
 *
 * 包格式（对应 EaglerXBungee 源码 HttpWebSocketHandler/HandshakePacketTypes）：
 *   版本包（首包，无 op）：byte legacy=2; ushort[] eagler版本; ushort[] MC版本;
 *                          str brand; str version; bool auth; str authUser
 *   0x02 服务器版本：byte op; ushort eagler; ushort mc; str brand; str ver;
 *                    byte authMethod=0; ushort salt=0
 *   0x04 登录请求：byte op; str username; str server; str password; bool cookie; str cookie
 *   0x05 允许登录：byte op; str username; long uuidMsb; long uuidLsb
 *   0x07 profile：byte op; (V4) byte count; count × {str type; ushort len; bytes}
 *   0x08 完成登录（空）
 *   0x09 服务器完成（空）
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "mbedtls/md5.h"

#include "mc_eagler.h"
#include "mc_proto.h"

static const char *TAG = "mc_eagler";

#define EAGLER_VER      4               /* 我们支持的最高 Eagler 协议版本 */
#define MC_VER          47

#define OP_SERVER_VERSION      0x02
#define OP_SERVER_ALLOW_LOGIN  0x05
#define OP_SERVER_DENY_LOGIN   0x06
#define OP_SERVER_FINISH       0x09
#define OP_SERVER_ERROR        0xFF

#define OP_CLIENT_HELLO        0x01
#define OP_CLIENT_REQUEST_LOGIN 0x04
#define OP_CLIENT_PROFILE_DATA  0x07
#define OP_CLIENT_FINISH_LOGIN  0x08

/* ---------------- 小工具 ---------------- */
static const uint8_t *rp;
static size_t rlen, roff;

static void rd_init(const uint8_t *d, size_t n) { rp = d; rlen = n; roff = 0; }
static bool rd_u8(uint8_t *v)
{
    if (roff + 1 > rlen) return false;
    *v = rp[roff++];
    return true;
}
static bool rd_u16(uint16_t *v)
{
    if (roff + 2 > rlen) return false;
    *v = (uint16_t)(((uint16_t)rp[roff] << 8) | rp[roff + 1]);
    roff += 2;
    return true;
}
static bool rd_bool(bool *v) { uint8_t t; if (!rd_u8(&t)) return false; *v = t != 0; return true; }
static bool rd_str(char *out, size_t cap)
{
    uint8_t n;
    if (!rd_u8(&n) || (size_t)n + 1 > cap) return false;
    if (roff + n > rlen) return false;
    memcpy(out, rp + roff, n);
    roff += n;
    out[n] = '\0';
    return true;
}
static bool rd_bytes(uint8_t *out, size_t cap, size_t *got)
{
    uint16_t n;
    if (!rd_u16(&n)) return false;
    if (n > cap || roff + n > rlen) return false;
    memcpy(out, rp + roff, n);
    roff += n;
    if (got) *got = n;
    return true;
}

static void send_error(mc_client_t *c, uint8_t code, const char *msg)
{
    uint8_t buf[400];
    size_t ml = strlen(msg);
    if (ml > 250) ml = 250;
    buf[0] = OP_SERVER_ERROR;
    buf[1] = code;
    buf[2] = (uint8_t)ml;
    memcpy(buf + 3, msg, ml);
    mc_ws_send_binary(c, buf, 3 + ml);
    mc_ws_close_client(c);
}

static void send_deny(mc_client_t *c, const char *msg)
{
    uint8_t buf[300];
    size_t ml = strlen(msg);
    if (ml > 250) ml = 250;
    buf[0] = OP_SERVER_DENY_LOGIN;
    buf[1] = (uint8_t)ml;
    memcpy(buf + 2, msg, ml);
    mc_ws_send_binary(c, buf, 2 + ml);
    mc_ws_close_client(c);
}

static void gen_offline_uuid(const char *name, uint64_t *msb, uint64_t *lsb)
{
    const char prefix[] = "OfflinePlayer:";
    char buf[64];
    snprintf(buf, sizeof(buf), "%s%s", prefix, name);
    unsigned char d[16];
    mbedtls_md5_context ctx;
    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    mbedtls_md5_update(&ctx, (const unsigned char *)buf, strlen(buf));
    mbedtls_md5_finish(&ctx, d);
    mbedtls_md5_free(&ctx);
    d[6] = (unsigned char)((d[6] & 0x0F) | 0x30);
    d[8] = (unsigned char)((d[8] & 0x3F) | 0x80);
    uint64_t m = 0, l = 0;
    for (int i = 0; i < 8; i++) m = (m << 8) | d[i];
    for (int i = 8; i < 16; i++) l = (l << 8) | d[i];
    *msb = m; *lsb = l;
}

/* ---------------- 首包：版本协商 ---------------- */
static bool handle_hello(mc_client_t *c, const uint8_t *data, size_t len)
{
    rd_init(data, len);

    uint8_t op;
    if (!rd_u8(&op)) return false;
    /* 首字节是包 ID：客户端 Hello = 0x01（不是 0x02，0x02 是服务器回包） */
    if (op != OP_CLIENT_HELLO) {
        send_error(c, 0x08, "Unsupported client (need EaglercraftX 1.8)");
        return false;
    }

    uint8_t legacy;
    if (!rd_u8(&legacy)) return false;
    if (legacy != 2) {
        send_error(c, 0x08, "Unsupported client (need EaglercraftX 1.8)");
        return false;
    }

    /* 客户端 Eagler 协议版本列表 */
    uint16_t cnt;
    if (!rd_u16(&cnt) || cnt > 64) return false;
    uint8_t best_eagler = 0;
    for (uint16_t i = 0; i < cnt; i++) {
        uint16_t v;
        if (!rd_u16(&v)) return false;
        if (v <= EAGLER_VER && v >= 2 && v > best_eagler) best_eagler = (uint8_t)v;
    }
    if (best_eagler == 0) {
        send_error(c, 0x08, "Unsupported Eagler protocol version");
        return false;
    }

    /* MC 协议版本列表，需要 47 */
    if (!rd_u16(&cnt) || cnt > 64) return false;
    bool mc47 = false;
    for (uint16_t i = 0; i < cnt; i++) {
        uint16_t v;
        if (!rd_u16(&v)) return false;
        if (v == MC_VER) mc47 = true;
    }
    if (!mc47) {
        send_error(c, 0x08, "This server runs Minecraft 1.8.8 only");
        return false;
    }

    char brand[64], ver[64];
    if (!rd_str(brand, sizeof(brand)) || !rd_str(ver, sizeof(ver))) return false;

    /* auth 标志 + 预认证用户名（忽略） */
    bool auth; uint8_t auth_user_len;
    if (!rd_bool(&auth) || !rd_u8(&auth_user_len)) return false;
    if (roff + auth_user_len > rlen) return false;
    roff += auth_user_len;

    if (roff != rlen) {
        send_error(c, 0x02, "Invalid hello packet");
        return false;
    }

    c->eagler_proto = best_eagler;
    c->mc_ver = MC_VER;

    ESP_LOGI(TAG, "客户端 %s %s (eagler v%d, mc %d)", brand, ver, best_eagler, MC_VER);

    /* 回 0x02 */
    uint8_t out[256];
    size_t o = 0;
    out[o++] = OP_SERVER_VERSION;
    out[o++] = (uint8_t)((best_eagler >> 8) & 0xFF);
    out[o++] = (uint8_t)(best_eagler & 0xFF);
    out[o++] = (uint8_t)((MC_VER >> 8) & 0xFF);
    out[o++] = (uint8_t)(MC_VER & 0xFF);
    const char *sb = "ESP32-P4 MC";
    out[o++] = (uint8_t)strlen(sb);
    memcpy(out + o, sb, strlen(sb)); o += strlen(sb);
    const char *sv = "1.8.8";
    out[o++] = (uint8_t)strlen(sv);
    memcpy(out + o, sv, strlen(sv)); o += strlen(sv);
    out[o++] = 0x00;                    /* 无认证 */
    out[o++] = 0x00; out[o++] = 0x00;   /* salt 长度 0 */
    mc_ws_send_binary(c, out, o);
    return true;
}

/* ---------------- 登录请求 0x04 ---------------- */
static bool handle_login_request(mc_client_t *c, const uint8_t *data, size_t len)
{
    rd_init(data, len);

    uint8_t op;
    if (!rd_u8(&op) || op != OP_CLIENT_REQUEST_LOGIN) return false;

    char username[32];
    if (!rd_str(username, sizeof(username))) return false;

    /* 校验用户名 */
    size_t ul = strlen(username);
    if (ul < 3) { send_deny(c, "Username must be at least 3 characters"); return false; }
    if (ul > 16) { send_deny(c, "Username must be under 16 characters"); return false; }
    for (size_t i = 0; i < ul; i++) {
        char ch = username[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
              || (ch >= '0' && ch <= '9') || ch == '_')) {
            send_deny(c, "Invalid characters in username");
            return false;
        }
    }

    char server[64];
    if (!rd_str(server, sizeof(server))) return false;

    uint8_t pw_len;
    if (!rd_u8(&pw_len)) return false;
    if (roff + pw_len > rlen) return false;
    roff += pw_len;

    /* V4 cookie 字段（eagler_proto>=4 时存在；其他版本包到此为止） */
    if (c->eagler_proto >= 4) {
        bool cookie;
        uint8_t cookie_len;
        if (!rd_bool(&cookie) || !rd_u8(&cookie_len)) return false;
        if (cookie && cookie_len > 0) {
            if (roff + cookie_len > rlen) return false;
            roff += cookie_len;
        } else if (cookie_len > 0) {
            return false;
        }
    }

    if (roff != rlen) {
        send_error(c, 0x02, "Invalid login packet");
        return false;
    }

    strncpy(c->username, username, sizeof(c->username) - 1);
    c->username[sizeof(c->username) - 1] = '\0';
    gen_offline_uuid(c->username, &c->uuid_msb, &c->uuid_lsb);

    ESP_LOGI(TAG, "玩家 '%s' 请求登录 (uuid=%016llx%016llx)",
             c->username,
             (unsigned long long)c->uuid_msb, (unsigned long long)c->uuid_lsb);

    /* 回 0x05 */
    uint8_t out[64];
    size_t o = 0;
    out[o++] = OP_SERVER_ALLOW_LOGIN;
    out[o++] = (uint8_t)strlen(c->username);
    memcpy(out + o, c->username, strlen(c->username)); o += strlen(c->username);
    for (int i = 7; i >= 0; i--) out[o++] = (uint8_t)((c->uuid_msb >> (i * 8)) & 0xFF);
    for (int i = 7; i >= 0; i--) out[o++] = (uint8_t)((c->uuid_lsb >> (i * 8)) & 0xFF);
    mc_ws_send_binary(c, out, o);
    return true;
}

/* ---------------- profile data 0x07（可忽略） ---------------- */
static bool handle_profile(mc_client_t *c, const uint8_t *data, size_t len)
{
    rd_init(data, len);
    uint8_t op;
    if (!rd_u8(&op) || op != OP_CLIENT_PROFILE_DATA) return false;

    if (c->eagler_proto >= 4) {
        uint8_t count;
        if (!rd_u8(&count) || count > 12) return false;
        for (uint8_t i = 0; i < count; i++) {
            char type[64];
            if (!rd_str(type, sizeof(type))) return false;
            uint16_t dl;
            if (!rd_u16(&dl)) return false;
            if (roff + dl > rlen) return false;
            roff += dl;
        }
    } else {
        char type[64];
        if (!rd_str(type, sizeof(type))) return false;
        uint16_t dl;
        if (!rd_u16(&dl)) return false;
        if (roff + dl > rlen) return false;
        roff += dl;
    }
    ESP_LOGD(TAG, "玩家 %s 发送 profile 数据 (%d 字节)", c->username, (int)len);
    return true;
}

/* ---------------- 入口 ---------------- */
void mc_eagler_on_binary(mc_client_t *c, const uint8_t *data, size_t len)
{
    if (!c->active || c->state != CS_EAGLER) return;

    /* 首包无 op 前缀（版本协商） */
    if (c->eagler_proto == 0) {
        if (handle_hello(c, data, len)) {
            ESP_LOGI(TAG, "版本协商完成，等待登录请求");
        }
        return;
    }

    if (len == 0) return;
    switch (data[0]) {
    case OP_CLIENT_REQUEST_LOGIN:
        handle_login_request(c, data, len);
        break;
    case OP_CLIENT_PROFILE_DATA:
        handle_profile(c, data, len);
        break;
    case OP_CLIENT_FINISH_LOGIN: {
        if (c->username[0] == '\0') {
            send_error(c, 0x08, "Login not requested");
            return;
        }
        if (len != 1) {
            send_error(c, 0x02, "Invalid finish packet");
            return;
        }
        ESP_LOGI(TAG, "玩家 %s 完成握手，进入 MC 协议", c->username);
        /* 0x09 完成 */
        uint8_t fin = OP_SERVER_FINISH;
        mc_ws_send_binary(c, &fin, 1);
        mc_proto_enter_login(c);
        break;
    }
    default:
        send_error(c, 0x01, "Unknown packet");
        break;
    }
}

void mc_eagler_client_closed(mc_client_t *c)
{
    (void)c;
}
