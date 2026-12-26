/**
 * @file    host_usb_stub.c
 * @brief   Stand-in for drivers/usb_cdc.c: an 8 KB TX ring the "host" drains
 *          (or not, when stalled) and an RX queue fed by the test.
 */
#include <string.h>
#include "host.h"
#include "drivers/usb_cdc.h"

static usb_cdc_state_t s_st;
static char   s_tx[USB_CDC_TX_RING_SIZE];   /* pending (not yet read by the host) */
static size_t s_tx_len;
static char   s_seen[1u << 20];             /* everything the host has read */
static size_t s_seen_len;
static size_t s_seen_taken;
static bool   s_stalled;
static char   s_rx[1u << 16];
static size_t s_rx_len;
static size_t s_rx_pos;

static void drain(void)
{
    if (!s_stalled && (s_tx_len > 0u)) {
        if (s_seen_len + s_tx_len <= sizeof(s_seen)) {
            memcpy(&s_seen[s_seen_len], s_tx, s_tx_len);
            s_seen_len += s_tx_len;
        }
        s_tx_len = 0u;
    }
}

void usb_host_set(bool configured, bool dtr)
{
    if (configured && !s_st.configured) {
        s_st.sessions++;
        s_st.dtr = false;
    }
    if (!configured) {
        s_tx_len = 0u;
        dtr = false;
    }
    s_st.enabled = true;
    s_st.clock_ok = true;
    s_st.vbus = configured;
    s_st.attached = configured;
    s_st.configured = configured;
    if (dtr && !s_st.dtr) {
        s_st.dtr_rises++;
    }
    s_st.dtr = dtr;
    s_st.baud = 921600u;
}

void usb_host_feed(const char *data, size_t len)
{
    if (s_rx_pos == s_rx_len) {
        s_rx_pos = 0u;
        s_rx_len = 0u;
    }
    memcpy(&s_rx[s_rx_len], data, len);
    s_rx_len += len;
}

size_t usb_host_take(char *out, size_t cap)
{
    size_t n;
    drain();
    n = s_seen_len - s_seen_taken;
    if (n > cap - 1u) {
        n = cap - 1u;
    }
    memcpy(out, &s_seen[s_seen_taken], n);
    out[n] = '\0';
    s_seen_taken += n;
    return n;
}

void usb_host_stall(bool stalled)
{
    s_stalled = stalled;
    drain();
}

size_t usb_host_pending(void)
{
    return s_tx_len;
}

void usb_host_reset_counters(void)
{
    s_st.rx_bytes = 0u;
    s_st.tx_bytes = 0u;
}

void usb_host_worst(void)
{
    s_st.baud = 4294967295u;
    s_st.rx_bytes = 4294967295u;
    s_st.tx_bytes = 4000000000u;
    s_st.high_speed = false;
}

/* ---- driver API ---- */
void usb_cdc_init(const uint8_t mac[6]) { (void)mac; }
void usb_cdc_task(void) { drain(); }
void usb_cdc_get_state(usb_cdc_state_t *st) { drain(); *st = s_st; }
bool usb_cdc_configured(void) { return s_st.configured; }

uint16_t usb_cdc_tx_free(void)
{
    if (!s_st.configured) {
        return 0u;
    }
    return (uint16_t)(USB_CDC_TX_RING_SIZE - 1u - s_tx_len);
}

bool usb_cdc_write(const void *data, uint16_t len)
{
    if (len == 0u) {
        return true;
    }
    if (len > usb_cdc_tx_free()) {
        return false;
    }
    memcpy(&s_tx[s_tx_len], data, len);
    s_tx_len += len;
    s_st.tx_bytes += len;
    drain();
    return true;
}

void usb_cdc_tx_flush(void)
{
    s_tx_len = 0u;
}

uint16_t usb_cdc_read(uint8_t *buf, uint16_t max)
{
    size_t n = s_rx_len - s_rx_pos;
    if (n > max) {
        n = max;
    }
    memcpy(buf, &s_rx[s_rx_pos], n);
    s_rx_pos += n;
    s_st.rx_bytes += (uint32_t)n;
    return (uint16_t)n;
}
