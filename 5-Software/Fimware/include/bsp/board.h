/**
 * @file    board.h
 * @brief   On-board I/O: user LEDs, user button, power-source input, PHY control
 *          pins, Ethernet pin set-up and unused pins.
 */
#ifndef BSP_BOARD_H
#define BSP_BOARD_H

#include <stdint.h>
#include <stdbool.h>

#define LED_GREEN   1u      /* D8, LED1_DRV, RF0 (pin 56) */
#define LED_YELLOW  2u      /* D9, LED2_DRV, RF1 (pin 57) */

/** Put every on-board pin in its working state. PHY is held in reset. */
void board_init(void);

void led_set(uint8_t led, bool on);
bool led_get(uint8_t led);

/** Raw (not debounced) state of SW2: true = pressed (pin low). */
bool button_raw_pressed(void);

/** Raw level of PWR_SRC_POE (RD11, pin 45). */
uint8_t pwrsrc_pin_level(void);

typedef enum { PWRSRC_UNKNOWN = 0, PWRSRC_POE, PWRSRC_USB } pwrsrc_t;

/** Decoded power source (see BSP_PWRSRC_PULLUP_FITTED in board_config.h). */
pwrsrc_t pwrsrc_get(void);
const char *pwrsrc_name(pwrsrc_t p);
bool pwrsrc_detect_supported(void);

/** PHY nRST control (RD5, pin 53). true = hold the LAN8742A in reset. */
void phy_reset_hold(bool hold);

/** PHY nINT (RD0, pin 46): true = interrupt pending (pin low). */
bool phy_int_asserted(void);

#endif /* BSP_BOARD_H */
