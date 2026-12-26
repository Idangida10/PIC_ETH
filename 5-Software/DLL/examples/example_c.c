/*
 * example_c.c - uses every main function of pic_eth.dll once.
 *
 *   example_c                       find the boards, use the only one
 *   example_c 192.168.1.50          use this board
 *   example_c 04:91:62:a1:b2:c3     reach this board by MAC (broadcast target mode)
 *   example_c --sim                 use tools\sim_board.py on this PC
 *
 * Exit code 0 when every step gave the expected result, else 1.
 * Build: build_dll.bat (cl example_c.c pic_eth.lib); pic_eth.dll must be next to the exe.
 */
#define _CRT_SECURE_NO_WARNINGS     /* _snprintf */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pic_eth.h"

static int failures;

/* Print one step; 'want' is the expected return code. */
static void step(const char *what, int code, int want, PIC_ETH_HANDLE h, const char *detail)
{
    char err[PIC_ETH_ERROR_SIZE];
    pic_eth_last_error(h, err, sizeof(err));
    printf("%-34s %-20s %s%s%s\n", what, pic_eth_strerror(code), detail ? detail : "",
           (detail && err[0]) ? "  " : "", code != PIC_ETH_OK ? err : "");
    if (code != want) {
        printf("    ^ expected %s\n", pic_eth_strerror(want));
        failures++;
    }
}

int main(int argc, char **argv)
{
    static char buf[PIC_ETH_DISCOVER_SIZE];
    char text[256], detail[300];
    const char *where = NULL;
    int flags = 0, port = 0, i, n = 0, r, value, mv, passed;
    double temp;
    PIC_ETH_HANDLE h = NULL, bad = NULL;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sim") == 0)
            flags |= PIC_ETH_SIM;
        else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc)
            port = atoi(argv[++i]);
        else
            where = argv[i];
    }
    printf("pic_eth.dll %s (%u-bit)\n", pic_eth_version(), (unsigned)(sizeof(void *) * 8));

    r = pic_eth_discover(NULL, 0, 1000, flags, buf, sizeof(buf), &n);
    _snprintf(detail, sizeof(detail), "%d board(s)", n);
    step("discover", r, PIC_ETH_OK, NULL, detail);
    if (r == PIC_ETH_OK && n > 0 && pic_eth_json_get(buf, "[0].name", text, sizeof(text)) == PIC_ETH_OK)
        printf("    first: %s\n", text);

    if (where != NULL && strlen(where) == 17 && where[2] == ':')
        r = pic_eth_open_mac(where, NULL, port, 500, 3, flags, &h);
    else
        r = pic_eth_open(where, port, 0, 500, 3, flags, &h);
    step("open", r, PIC_ETH_OK, NULL, where ? where : "(the only board)");
    if (r != PIC_ETH_OK)
        return 1;

    r = pic_eth_status(h, buf, sizeof(buf));
    detail[0] = 0;
    if (r == PIC_ETH_OK && pic_eth_json_get_double(buf, "temp_c", &temp) == PIC_ETH_OK &&
        pic_eth_json_get(buf, "name", text, sizeof(text)) == PIC_ETH_OK)
        _snprintf(detail, sizeof(detail), "%s, %.1f C", text, temp);
    step("status", r, PIC_ETH_OK, h, detail);

    r = pic_eth_selftest(h, buf, sizeof(buf), &passed);
    step("selftest", r, PIC_ETH_OK, h, passed ? "PASS" : "FAIL");

    r = pic_eth_gpio_get(h, NULL, buf, sizeof(buf), NULL);
    detail[0] = 0;
    if (r == PIC_ETH_OK && pic_eth_json_get(buf, "pins[0].pin", text, sizeof(text)) == PIC_ETH_OK)
        _snprintf(detail, sizeof(detail), "first pin %s", text);
    step("gpio_get (all)", r, PIC_ETH_OK, h, detail);

    r = pic_eth_gpio_mode(h, "J4.3", "out", NULL, -1, 0, buf, sizeof(buf));
    step("gpio_mode J4.3 (RG6) out, 0", r, PIC_ETH_OK, h, NULL);
    r = pic_eth_gpio_set(h, "RG6", 1, buf, sizeof(buf));
    step("gpio_set RG6 1", r, PIC_ETH_OK, h, NULL);
    r = pic_eth_gpio_get(h, "RG6", buf, sizeof(buf), &value);
    _snprintf(detail, sizeof(detail), "value %d", value);
    step("gpio_get RG6", r, PIC_ETH_OK, h, detail);
    if (value != 1) {
        printf("    ^ expected value 1\n");
        failures++;
    }

    r = pic_eth_adc_read(h, NULL, 4, buf, sizeof(buf), &mv);
    _snprintf(detail, sizeof(detail), "first %d mV", mv);
    step("adc_read (all analog pins)", r, PIC_ETH_OK, h, detail);

    step("led 1 blink", pic_eth_led(h, 1, "blink", NULL, 0), PIC_ETH_OK, h, NULL);
    step("led 1 auto", pic_eth_led(h, 1, "auto", NULL, 0), PIC_ETH_OK, h, NULL);
    step("identify 3 s", pic_eth_identify(h, 3, NULL, 0), PIC_ETH_OK, h, NULL);

    r = pic_eth_config_get(h, buf, sizeof(buf));
    detail[0] = 0;
    if (r == PIC_ETH_OK && pic_eth_json_get(buf, "cfg_mode", text, sizeof(text)) == PIC_ETH_OK)
        _snprintf(detail, sizeof(detail), "cfg_mode %s", text);
    step("config_get", r, PIC_ETH_OK, h, detail);

    r = pic_eth_request(h, "{\"cmd\":\"gpio_get\",\"pin\":\"J4.3\"}", buf, sizeof(buf));
    detail[0] = 0;
    if (r == PIC_ETH_OK && pic_eth_json_get(buf, "mode", text, sizeof(text)) == PIC_ETH_OK)
        _snprintf(detail, sizeof(detail), "mode %s", text);
    step("request {\"cmd\":\"gpio_get\",...}", r, PIC_ETH_OK, h, detail);

    r = pic_eth_gpio_get(h, "RZ9", buf, sizeof(buf), NULL);
    step("gpio_get RZ9 (no such pin)", r, PIC_ETH_ERR_BOARD, h, "");

    r = pic_eth_gpio_mode(h, "RG6", "fast", NULL, -1, -1, NULL, 0);
    step("gpio_mode RG6 \"fast\" (bad mode)", r, PIC_ETH_ERR_ARG, h, "");

    r = pic_eth_status(h, buf, 16);
    step("status into 16 bytes", r, PIC_ETH_ERR_BUFFER, h, "");

    /* the same board on a port where nobody answers */
    if (where == NULL || !(strlen(where) == 17 && where[2] == ':')) {
        char ip[64] = "127.0.0.1";
        if (where != NULL)
            _snprintf(ip, sizeof(ip), "%s", where);
        else if (pic_eth_status(h, buf, sizeof(buf)) == PIC_ETH_OK)
            pic_eth_json_get(buf, "ip", ip, sizeof(ip));
        r = pic_eth_open(ip, (port ? port : 5000) + 1, 0, 200, 2, flags, &bad);
        if (r == PIC_ETH_OK) {
            r = pic_eth_status(bad, buf, sizeof(buf));
            step("status on the wrong port", r, PIC_ETH_ERR_TIMEOUT, bad, "");
            pic_eth_close(bad);
        }
    }

    step("close", pic_eth_close(h), PIC_ETH_OK, NULL, NULL);
    step("status after close", pic_eth_status(h, buf, sizeof(buf)), PIC_ETH_ERR_HANDLE, NULL, "");

    printf("%s: %d unexpected result(s)\n", failures ? "FAILED" : "OK", failures);
    return failures ? 1 : 0;
}
