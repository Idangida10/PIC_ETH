/**
 * @file    config_store.c
 * @brief   Board settings record in the 24AA02E48 user EEPROM.
 */
#include <string.h>
#include "app/config_store.h"
#include "drivers/eeprom_24aa02e48.h"
#include "net/net.h"

#define CFG_ADDR        0x00u
#define CFG_VERSION     1u
#define CFG_LEN         0x34u       /* bytes covered by the CRC */
#define CFG_STORE_LEN   0x38u       /* written length (whole 8-byte pages) */

static uint16_t crc16_ccitt(const uint8_t *p, uint16_t n)
{
    uint16_t crc = 0xFFFFu;
    uint16_t i;
    while (n-- != 0u) {
        crc ^= (uint16_t)((uint16_t)*p++ << 8);
        for (i = 0u; i < 8u; i++) {
            crc = ((crc & 0x8000u) != 0u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void config_defaults(board_cfg_t *c, const uint8_t mac[6])
{
    static const char hex[] = "0123456789abcdef";
    char *p;
    unsigned i;

    memset(c, 0, sizeof(*c));
    c->valid = false;
    c->use_static = false;
    strcpy(c->name, "pic-eth-");
    p = &c->name[8];
    for (i = 3u; i < 6u; i++) {
        *p++ = hex[mac[i] >> 4];
        *p++ = hex[mac[i] & 0x0Fu];
    }
    *p = '\0';
}

bool config_name_valid(const char *name)
{
    size_t n = strlen(name);
    size_t i;
    if ((n == 0u) || (n > CFG_NAME_MAX) || (name[0] == '-') || (name[n - 1u] == '-')) {
        return false;
    }
    for (i = 0u; i < n; i++) {
        char ch = name[i];
        bool ok = ((ch >= 'a') && (ch <= 'z')) || ((ch >= 'A') && (ch <= 'Z')) ||
                  ((ch >= '0') && (ch <= '9')) || (ch == '-');
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool config_load(board_cfg_t *c, const uint8_t mac[6])
{
    uint8_t r[CFG_STORE_LEN];

    config_defaults(c, mac);
    if (!eeprom_read(CFG_ADDR, r, CFG_STORE_LEN)) {
        return false;
    }
    if ((r[0] != 'P') || (r[1] != 'E') || (r[2] != CFG_VERSION) || (r[3] != CFG_LEN) ||
        (crc16_ccitt(r, CFG_LEN) != rd16(&r[CFG_LEN]))) {
        return true;                    /* blank or corrupt: defaults */
    }
    c->use_static = (r[4] == 1u);
    c->ip   = rd32(&r[0x08]);
    c->mask = rd32(&r[0x0C]);
    c->gw   = rd32(&r[0x10]);
    r[0x14 + CFG_NAME_MAX] = '\0';
    if (config_name_valid((const char *)&r[0x14])) {
        strcpy(c->name, (const char *)&r[0x14]);
    }
    if (c->use_static && (!mask_is_valid(c->mask) || !ip_is_unicast_host(c->ip, c->mask))) {
        c->use_static = false;          /* unusable static record: fall back to DHCP */
    }
    c->valid = true;
    return true;
}

bool config_save(board_cfg_t *c)
{
    uint8_t r[CFG_STORE_LEN];

    memset(r, 0xFF, sizeof(r));
    memset(r, 0, CFG_LEN);
    r[0] = 'P';
    r[1] = 'E';
    r[2] = CFG_VERSION;
    r[3] = CFG_LEN;
    r[4] = c->use_static ? 1u : 0u;
    wr32(&r[0x08], c->ip);
    wr32(&r[0x0C], c->mask);
    wr32(&r[0x10], c->gw);
    strncpy((char *)&r[0x14], c->name, CFG_NAME_MAX);
    wr16(&r[CFG_LEN], crc16_ccitt(r, CFG_LEN));
    if (!eeprom_write(CFG_ADDR, r, CFG_STORE_LEN)) {
        return false;
    }
    c->valid = true;
    return true;
}

bool config_erase(void)
{
    uint8_t blank[8];
    memset(blank, 0xFF, sizeof(blank));
    return eeprom_write(CFG_ADDR, blank, sizeof(blank));
}
