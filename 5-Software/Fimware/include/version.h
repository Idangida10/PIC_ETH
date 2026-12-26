/**
 * @file    version.h
 * @brief   Firmware version. Bump FW_VERSION_* for every released .hex.
 */
#ifndef VERSION_H
#define VERSION_H

#define FW_VERSION_MAJOR        1
#define FW_VERSION_MINOR        1
#define FW_VERSION_PATCH        0

#define FW_STR_(x)              #x
#define FW_STR(x)               FW_STR_(x)
#define FW_VERSION_STRING       FW_STR(FW_VERSION_MAJOR) "." FW_STR(FW_VERSION_MINOR) "." FW_STR(FW_VERSION_PATCH)

/* 16-bit value also written to the DEVCFG3 USERID field (readable by the programmer) */
#define FW_VERSION_USERID       ((FW_VERSION_MAJOR << 12) | (FW_VERSION_MINOR << 4) | FW_VERSION_PATCH)

/* The same value as one literal token (0x1010 for 1.1.0) for "#pragma config USERID",
 * which does not expand macros (config_bits.c builds the pragma with _Pragma and checks
 * this against FW_VERSION_USERID). Valid while every version field is 0..9. */
#define FW_HEX_USERID_(a, b, c) 0x ## a ## 0 ## b ## c
#define FW_HEX_USERID(a, b, c)  FW_HEX_USERID_(a, b, c)
#define FW_VERSION_USERID_LIT   FW_HEX_USERID(FW_VERSION_MAJOR, FW_VERSION_MINOR, FW_VERSION_PATCH)

/* USB bcdDevice: the firmware version as BCD 0xJJMN (1.1.0 -> 0x0110) */
#define FW_VERSION_BCD          ((FW_VERSION_MAJOR << 8) | (FW_VERSION_MINOR << 4) | FW_VERSION_PATCH)

#define FW_BUILD_STRING         __DATE__ " " __TIME__

/* Application protocol version (Docs: "UDP protocol"); adding the USB transport is not breaking */
#define PROTO_VERSION           1

#endif /* VERSION_H */
