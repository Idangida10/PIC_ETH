/**
 * @file    udp_main.c
 * @brief   Runs a fixed list of UDP requests through app_proto (built once
 *          with the 1.0.1 sources, once with 1.1.0) and prints every reply.
 *          compare_udp.py checks that both print the same bytes.
 */
#include <stdio.h>
#include <string.h>
#include "host.h"
#include "app/app.h"

#define DISC 30303u
#define CMD  5000u
#define PC   0xC0A8010AUL       /* 192.168.1.10 */

typedef struct {
    uint16_t    port;
    int         bcast;
    uint16_t    sport;
    uint32_t    advance_ms;
    const char *data;
} udp_case_t;

static const udp_case_t k_cases[] = {
    { DISC, 1, 50001, 0, "{\"v\":1,\"cmd\":\"discover\",\"seq\":1}" },
    { DISC, 0, 50001, 0, "{\"cmd\":\"discover\"}\n" },
    { DISC, 1, 50001, 0, "{\"cmd\":\"status\",\"seq\":2}" },
    { DISC, 1, 50001, 0, "not json" },
    { DISC, 1, 50001, 0, "{\"seq\":3}" },
    { CMD,  0, 50002, 0, "{\"v\":1,\"cmd\":\"discover\",\"seq\":4}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"status\",\"seq\":5}" },
    { CMD,  0, 50002, 100, "{\"cmd\":\"status\",\"seq\":5}" },                 /* duplicate: cached */
    { CMD,  0, 50003, 0, "{\"cmd\":\"status\",\"seq\":5}" },                   /* other port: executed */
    { CMD,  0, 50002, 4000, "{\"cmd\":\"status\",\"seq\":5}" },                /* after 3 s: executed */
    { CMD,  0, 50002, 0, "{\"cmd\":\"status\"" },
    { CMD,  1, 50002, 0, "{\"cmd\":\"status\"" },
    { CMD,  0, 50002, 0, "{\"seq\":6}" },
    { CMD,  0, 50002, 0, "{\"v\":2,\"cmd\":\"discover\",\"seq\":7}" },
    { CMD,  1, 50002, 0, "{\"cmd\":\"discover\",\"seq\":8}" },
    { CMD,  1, 50002, 0, "{\"cmd\":\"discover\",\"seq\":9,\"target\":\"04:91:62:A1:B2:C3\"}" },
    { CMD,  1, 50002, 0, "{\"cmd\":\"discover\",\"seq\":10,\"target\":\"04-91-62-a1-b2-c3\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"discover\",\"seq\":11,\"target\":\"04:91:62:a1:b2:c4\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"discover\",\"seq\":12,\"target\":5}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"discover\",\"seq\":13,\"target\":\"bad\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"nope\",\"seq\":14}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_get\",\"seq\":15}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_get\",\"seq\":16,\"pin\":\"j3.3\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_get\",\"seq\":17,\"pin\":\"X9\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_mode\",\"seq\":18,\"pin\":\"RG6\",\"mode\":\"out\",\"value\":1}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_set\",\"seq\":19,\"pin\":\"J4.3\",\"value\":false}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_set\",\"seq\":20,\"pin\":\"RG7\",\"value\":1}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_mode\",\"seq\":21,\"pin\":\"RG7\",\"mode\":\"in\",\"pull\":\"sideways\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_mode\",\"seq\":22,\"pin\":\"RG7\",\"mode\":\"analog\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_mode\",\"seq\":23,\"pin\":\"RG8\",\"mode\":\"in\",\"pull\":\"up\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"gpio_mode\",\"seq\":24,\"pin\":\"RG8\",\"mode\":\"in\",\"od\":true}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"adc_read\",\"seq\":25}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"adc_read\",\"seq\":26,\"pin\":\"AN1\",\"samples\":\"8\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"adc_read\",\"seq\":27,\"samples\":100}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"adc_read\",\"seq\":28,\"pin\":\"RG6\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"led\",\"seq\":29,\"led\":1,\"mode\":\"on\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"led\",\"seq\":30,\"led\":3,\"mode\":\"on\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"led\",\"seq\":31}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"identify\",\"seq\":32,\"seconds\":5}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"identify\",\"seq\":33,\"seconds\":100}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"reboot\",\"seq\":34,\"delay_ms\":100}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"reboot\",\"seq\":35,\"delay_ms\":50}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"config_get\",\"seq\":36}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"config_set\",\"seq\":37,\"name\":\"bench-1\",\"apply\":1}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"config_set\",\"seq\":38,\"ip_mode\":\"static\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"config_set\",\"seq\":39,\"ip_mode\":\"static\",\"ip\":\"10.0.0.5\",\"mask\":\"255.255.255.0\",\"gw\":\"10.0.0.1\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"config_set\",\"seq\":40,\"name\":\"-bad-\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"config_reset\",\"seq\":41}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"i2c_scan\",\"seq\":42}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"i2c_xfer\",\"seq\":43,\"addr\":\"0x50\",\"write\":\"fa\",\"read\":6}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"i2c_xfer\",\"seq\":44,\"addr\":80,\"write\":\"0011\"}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"i2c_xfer\",\"seq\":45,\"addr\":96,\"read\":1}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"i2c_xfer\",\"seq\":46,\"addr\":96}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"discover\",\"seq\":-5}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"discover\",\"seq\":47,\"x\":\"\\u0041\"}" },
    { CMD,  0, 50002, 0, "  {\"cmd\" : \"discover\" , \"seq\" : 48 }  \r\n" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"discover\",\"seq\":49,\"nested\":{\"a\":1}}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"discover\",\"seq\":50,\"f\":1.5}" },
    { CMD,  0, 50002, 0, "{\"cmd\":\"stream\",\"seq\":51,\"period_ms\":100}" },    /* 1.1.0: not_supported */
    { CMD,  0, 50002, 0, "{\"cmd\":\"selftest\",\"seq\":52}" },                     /* 1.1.0: 9 tests */
    { CMD,  0, 50002, 0, "{\"cmd\":\"status\",\"seq\":53}" },
};

int main(void)
{
    static char big[700];
    unsigned i;

    host_init();
    app_proto_init();
    for (i = 0u; i < sizeof(k_cases) / sizeof(k_cases[0]); i++) {
        const udp_case_t *c = &k_cases[i];
        host_ms += c->advance_ms;
        host_udp_case = (int)i;
        printf("@%03u\n", i);
        host_udp_deliver(c->port, c->bcast != 0, PC, c->sport, c->data, (uint16_t)strlen(c->data));
    }
    /* longer than 512 bytes: ignored on UDP */
    memset(big, ' ', sizeof(big));
    memcpy(big, "{\"cmd\":\"discover\",\"seq\":99,\"pad\":\"", 34);
    big[sizeof(big) - 2u] = '"';
    big[sizeof(big) - 1u] = '}';
    host_udp_case = (int)i;
    printf("@%03u\n", i);
    host_udp_deliver(CMD, false, PC, 50002, big, (uint16_t)sizeof(big));
    return 0;
}
