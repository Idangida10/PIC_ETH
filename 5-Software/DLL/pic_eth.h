/*
 * pic_eth.h - PIC_ETH board access DLL (pic_eth.dll), version 1.0.1, protocol v1.
 *
 * Plain C API for the PIC_ETH board's UDP/JSON protocol: discovery (port 30303), commands (port 5000),
 * broadcast target mode (reach a board by MAC), retries that reuse the request's seq.
 * It does the same as tools\pic_eth.py. See README.md in this folder for the full description.
 *
 * Calling convention: __stdcall (WINAPI) on x86; on x64 Windows has one convention. Names are exported
 * undecorated (pic_eth_open, not _pic_eth_open@28) through pic_eth.def, for C, C++, C#, Python, LabVIEW, VB.
 *
 * Strings: in and out are UTF-8 and zero-terminated. Out buffers: (char *out, int out_len) with out_len =
 * the buffer size in bytes including the terminating 0. out may be NULL (with out_len 0) if the reply is not
 * needed. PIC_ETH_REPLY_SIZE (2048) holds every board reply; discovery needs about 400 bytes per board.
 *
 * Thread safety: every function may be called from any thread. Calls on the same handle are serialized
 * (one request on the wire at a time per handle); different handles work in parallel.
 */
#ifndef PIC_ETH_H
#define PIC_ETH_H

#ifdef __cplusplus
extern "C" {
#endif

#define PIC_ETH_VERSION_TEXT   "1.0.1"   /* pic_eth_version() */
#define PIC_ETH_PROTOCOL       1         /* protocol version spoken */
#define PIC_ETH_REPLY_SIZE     2048      /* buffer that holds any board reply (replies are <= 1472 bytes) */
#define PIC_ETH_DISCOVER_SIZE  65536     /* buffer for pic_eth_discover() with many boards */
#define PIC_ETH_ERROR_SIZE     512       /* buffer for pic_eth_last_error() */

#ifdef _WIN32
#define PIC_ETH_CALL __stdcall
#else
#define PIC_ETH_CALL
#endif

/* Return codes. 0, 1 and 2 match the exit codes of tools\pic_eth.py. */
#define PIC_ETH_OK              0   /* success */
#define PIC_ETH_ERR_BOARD       1   /* the board answered "ok":false (err and msg in pic_eth_last_error), or the
                                       self-test ran and failed. The reply is still in out. */
#define PIC_ETH_ERR_TIMEOUT     2   /* no answer (timeout x tries), or no board answered the discovery */
#define PIC_ETH_ERR_ARG        -1   /* bad argument: NULL pointer, unknown mode, invalid JSON, request > 512 bytes */
#define PIC_ETH_ERR_BUFFER     -2   /* out is too small; the command WAS executed. pic_eth_last_reply() has it. */
#define PIC_ETH_ERR_NETWORK    -3   /* socket error (Winsock), or the host name cannot be resolved */
#define PIC_ETH_ERR_HANDLE     -4   /* invalid or closed handle, or too many open handles */
#define PIC_ETH_ERR_SEVERAL    -5   /* pic_eth_open without an IP: several boards answered; name one */
#define PIC_ETH_ERR_NOT_FOUND  -6   /* pic_eth_json_get*: the path is not in the JSON text */
#define PIC_ETH_ERR_REPLY      -7   /* the reply or the value does not have the expected form or type */

/* Flags for pic_eth_open, pic_eth_open_mac and pic_eth_discover. */
#define PIC_ETH_SIM             1   /* like the tools' --sim: talk to tools\sim_board.py on this PC (broadcast
                                       address 127.0.0.1, discovery port 30304) */

typedef struct pic_eth_board_s *PIC_ETH_HANDLE;   /* opaque; NULL is never a valid handle */

/* ---------------------------------------------------------------------------------------------------- general */

/* "1.0.1". The string is static; do not free it. */
const char * PIC_ETH_CALL pic_eth_version(void);

/* Short text for a return code, e.g. "PIC_ETH_ERR_TIMEOUT". Static; do not free. */
const char * PIC_ETH_CALL pic_eth_strerror(int code);

/* Code and text of the calling thread's last call. With a handle: the last call on that handle (any thread).
   Returns the code; out receives the text ("" after success). The text is cut to fit out_len. */
int PIC_ETH_CALL pic_eth_last_error(PIC_ETH_HANDLE h, char *out, int out_len);

/* ------------------------------------------------------------------------------------------------- discovery */

/* Broadcast a discover request and collect the answers for timeout_ms (0 = 1000 ms).
   bcast: NULL or "" = 255.255.255.255 (127.0.0.1 with PIC_ETH_SIM); a subnet broadcast such as "192.168.1.255";
          a comma list "a,b"; or "auto" (255.255.255.255 plus the /24 broadcast of every local IPv4 address).
   disc_port: 0 = 30303 (30304 with PIC_ETH_SIM).
   out: a JSON array, one object per board (MAC), each with the discover fields plus "_src" (the sender IP).
   *count (may be NULL): number of boards. Returns PIC_ETH_OK also when no board answered (count 0, out "[]"). */
int PIC_ETH_CALL pic_eth_discover(const char *bcast, int disc_port, int timeout_ms, int flags,
                                  char *out, int out_len, int *count);

/* --------------------------------------------------------------------------------------------- open / close */

/* Open a board by IP address or host name.
   ip: NULL or "" = run a discovery (1 s) and use the only board that answers, like the CLI without -b:
       none -> PIC_ETH_ERR_TIMEOUT, several -> PIC_ETH_ERR_SEVERAL (the list is in pic_eth_last_error).
   port: command port, 0 = 5000.  disc_port: used only for that discovery, 0 = 30303 (30304 with PIC_ETH_SIM).
   timeout_ms: wait per try, 0 = 500.  retries: tries per command, 0 = 3 (1 = no retry).
   No packet is sent when ip is given; the first command shows whether the board answers. */
int PIC_ETH_CALL pic_eth_open(const char *ip, int port, int disc_port, int timeout_ms, int retries, int flags,
                              PIC_ETH_HANDLE *handle);

/* Open a board by MAC address in broadcast target mode: requests go to the broadcast address with "target"
   set; only that board executes them, and it answers with a broadcast. Use it when the board's IP is not
   reachable (other subnet, 169.254.x.y, no address yet).
   mac: "04:91:62:a1:b2:c3" (also with '-' or '.' or no separators).
   bcast: NULL or "" = 255.255.255.255 (127.0.0.1 with PIC_ETH_SIM); with a list, the first address is used. */
int PIC_ETH_CALL pic_eth_open_mac(const char *mac, const char *bcast, int port, int timeout_ms, int retries,
                                  int flags, PIC_ETH_HANDLE *handle);

/* Change the timeout per try (ms, 0 = keep) and the tries per command (0 = keep). */
int PIC_ETH_CALL pic_eth_set_timeout(PIC_ETH_HANDLE h, int timeout_ms, int retries);

/* Close the handle and its socket. A call still running on another thread finishes first. */
int PIC_ETH_CALL pic_eth_close(PIC_ETH_HANDLE h);

/* -------------------------------------------------------------------------------------------- any request */

/* Send any request, given as one JSON object, e.g. {"cmd":"gpio_get","pin":"RB0"}.
   "v":1 is added if absent, "seq" is added if absent (an explicit seq is kept), and "target" in MAC mode.
   Retries reuse the seq; "i2c_xfer" is sent once. out receives the board's reply (a JSON object).
   Returns PIC_ETH_OK, PIC_ETH_ERR_BOARD if the reply has "ok":false, PIC_ETH_ERR_TIMEOUT, ... */
int PIC_ETH_CALL pic_eth_request(PIC_ETH_HANDLE h, const char *json_request, char *out, int out_len);

/* The last reply received on this handle (also after PIC_ETH_ERR_BOARD or PIC_ETH_ERR_BUFFER).
   *needed (may be NULL) = its size including the terminating 0, or 0 if there is none. */
int PIC_ETH_CALL pic_eth_last_reply(PIC_ETH_HANDLE h, char *out, int out_len, int *needed);

/* ------------------------------------------------------------------------------------------------- commands */
/* Each sends one command and copies the reply (a JSON object) to out. */

int PIC_ETH_CALL pic_eth_status(PIC_ETH_HANDLE h, char *out, int out_len);

/* *passed (may be NULL) = 1 if every fault test passed, else 0. Returns PIC_ETH_ERR_BOARD when the self-test
   failed (like the CLI's exit code 1); the reply with the failed tests is in out in both cases. */
int PIC_ETH_CALL pic_eth_selftest(PIC_ETH_HANDLE h, char *out, int out_len, int *passed);

/* pin NULL or "" = all 20 pins (reply key "pins"); else one pin by name ("RG6") or terminal ("J4.3").
   *value (may be NULL) = the pin's level 0/1 for one digital pin, else -1. */
int PIC_ETH_CALL pic_eth_gpio_get(PIC_ETH_HANDLE h, const char *pin, char *out, int out_len, int *value);

/* mode: "in", "out" or "analog".  pull: NULL = not sent, or "none", "up", "down".
   od (open drain): -1 = not sent, 0 or 1.  value: -1 = not sent, 0 or 1 (output level set with the mode). */
int PIC_ETH_CALL pic_eth_gpio_mode(PIC_ETH_HANDLE h, const char *pin, const char *mode, const char *pull, int od,
                                   int value, char *out, int out_len);

/* Drive an output pin: value 0 or 1. The pin must be in mode "out" (else PIC_ETH_ERR_BOARD, err "pin_mode"). */
int PIC_ETH_CALL pic_eth_gpio_set(PIC_ETH_HANDLE h, const char *pin, int value, char *out, int out_len);

/* pin NULL or "" = every pin in analog mode; samples: 0 = board default (4), else 1..64 averaged.
   *mv (may be NULL) = millivolts of the first entry (the pin asked for), or -1 if none. */
int PIC_ETH_CALL pic_eth_adc_read(PIC_ETH_HANDLE h, const char *pin, int samples, char *out, int out_len, int *mv);

/* led: 1 (green D8) or 2 (yellow D9).  mode: "auto", "on", "off" or "blink". */
int PIC_ETH_CALL pic_eth_led(PIC_ETH_HANDLE h, int led, const char *mode, char *out, int out_len);

/* Blink both LEDs so the board can be found. seconds: 0 = board default. */
int PIC_ETH_CALL pic_eth_identify(PIC_ETH_HANDLE h, int seconds, char *out, int out_len);

/* Reboot after delay_ms (-1 = board default). The board answers first, then restarts. */
int PIC_ETH_CALL pic_eth_reboot(PIC_ETH_HANDLE h, int delay_ms, char *out, int out_len);

/* The stored network settings. */
int PIC_ETH_CALL pic_eth_config_get(PIC_ETH_HANDLE h, char *out, int out_len);

/* Store network settings. NULL strings are not sent (kept). ip_mode: "dhcp" or "static".
   apply: -1 = not sent, 0 = at the next reboot, 1 = use them at once (the board may change its IP address). */
int PIC_ETH_CALL pic_eth_config_set(PIC_ETH_HANDLE h, const char *ip_mode, const char *ip, const char *mask,
                                    const char *gw, const char *name, int apply, char *out, int out_len);

/* Erase the stored settings (DHCP and the default name at the next reboot). */
int PIC_ETH_CALL pic_eth_config_reset(PIC_ETH_HANDLE h, char *out, int out_len);

/* I2C5 bus scan (0x08..0x77): reply key "found". */
int PIC_ETH_CALL pic_eth_i2c_scan(PIC_ETH_HANDLE h, char *out, int out_len);

/* Write then read (repeated start). addr 0x08..0x77. write_hex: NULL = no write, else hex bytes ("00", "0a 1b",
   "0x0a,0x1b"). read_len: -1 = no read, else 0..32. Sent once, never retried. */
int PIC_ETH_CALL pic_eth_i2c_xfer(PIC_ETH_HANDLE h, int addr, const char *write_hex, int read_len,
                                  char *out, int out_len);

/* ----------------------------------------------------------------------------------------------- JSON helpers */
/* Read one value from a JSON text (a reply). path: keys separated by '.', array items as [n]:
   "temp_c", "selftest.pass", "pins[3].mode", "adc[0].mv", "[0].ip" (discover list).
   Return PIC_ETH_ERR_NOT_FOUND if the path is missing, PIC_ETH_ERR_ARG if the text is not valid JSON. */

/* Strings without quotes (unescaped UTF-8), numbers as written, true / false / null, objects and arrays as
   JSON text. */
int PIC_ETH_CALL pic_eth_json_get(const char *json, const char *path, char *out, int out_len);

/* Integers, and true = 1 / false = 0. Other types: PIC_ETH_ERR_REPLY. */
int PIC_ETH_CALL pic_eth_json_get_int(const char *json, const char *path, int *value);

/* Numbers, and true = 1 / false = 0. */
int PIC_ETH_CALL pic_eth_json_get_double(const char *json, const char *path, double *value);

#ifdef __cplusplus
}
#endif

#endif /* PIC_ETH_H */
