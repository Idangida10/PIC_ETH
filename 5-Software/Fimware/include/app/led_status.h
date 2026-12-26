/**
 * @file    led_status.h
 * @brief   User LED patterns (D8 green = status, D9 yellow = faults/activity).
 *
 * Green D8 (auto mode):
 *   short 100 ms flash every 2 s ... no Ethernet link
 *   fast blink 4 Hz ................ link up, no IP address yet
 *   slow blink 1 Hz ................ link up and IP address configured
 * Yellow D9 (auto mode):
 *   off, 30 ms flash per command ... no fault
 *   N blinks, pause, repeat ........ fault code N (lowest active code shown):
 *     1 EEPROM MAC not readable (MCU factory or derived MAC in use)
 *     2 PHY not answering / wrong ID
 *     3 clock fault (not on SPLL, SYSCLK off by > 1 %, or SOSC not running)
 *     4 ADC/AVDD fault (AVDD outside 3.0..3.6 V or ADC not ready)
 *     5 no DHCP lease: fallback or link-local address in use
 *     6 last reset was a watchdog or CPU-exception reset (shown for 60 s)
 * Both alternating 4 Hz ............ identify (command or button)
 * Both on ......................... start-up lamp test / button held >= 5 s
 */
#ifndef APP_LED_STATUS_H
#define APP_LED_STATUS_H

#include <stdint.h>
#include <stdbool.h>

typedef enum { LEDM_AUTO = 0, LEDM_ON, LEDM_OFF, LEDM_BLINK } led_mode_t;

#define FAULT_EEPROM_MAC    1u
#define FAULT_PHY           2u
#define FAULT_CLOCK         3u
#define FAULT_ADC           4u
#define FAULT_NO_DHCP       5u
#define FAULT_LAST_RESET    6u

void led_status_init(void);

/** Call every main-loop pass (uses the ms tick). */
void led_status_task(void);

void led_status_set_mode(uint8_t led, led_mode_t mode);
led_mode_t led_status_get_mode(uint8_t led);
const char *led_mode_name(led_mode_t m);
bool led_mode_parse(const char *s, led_mode_t *m);

void led_status_set_fault(uint8_t code, bool active);
uint8_t led_status_fault_code(void);

void led_status_identify(uint32_t seconds);
void led_status_activity(void);

/** Both LEDs forced on (true) or back to normal (false). */
void led_status_force_on(bool on);

#endif /* APP_LED_STATUS_H */
