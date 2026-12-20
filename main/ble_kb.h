#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"

typedef struct {
    bool enabled;        /* switched on in the settings */
    bool available;      /* the C6 answered and the Bluetooth stack is up */
    bool advertising;
    bool pairing;        /* pairing window is open */
    int pairing_left_s;
    bool connected;      /* a bonded, encrypted host is connected and can receive keys */
    int bonded;          /* number of paired hosts */
    char peer[18];       /* address of the connected host */
    char error[48];      /* why Bluetooth is not available, if it is not */
} ble_status_t;

/* Pure policy helpers (kept free of NimBLE so they can be unit-tested on a PC). */
static inline bool ble_policy_link_allowed(bool encrypted, bool was_bonded, bool pairing_window_open)
{
    return encrypted && (was_bonded || pairing_window_open);
}
static inline bool ble_policy_should_advertise(bool pairing_window_open, int bonded)
{
    return pairing_window_open || bonded > 0;
}

/* Starts Bluetooth (in a background task: it waits for the C6). Safe to call once at boot. */
void ble_kb_init(const settings_t *s);
/* Opens the pairing window: the panel becomes discoverable for `seconds` and accepts new devices. */
void ble_kb_start_pairing(int seconds);
void ble_kb_stop_pairing(void);
/* Removes all pairings and disconnects. */
void ble_kb_forget_all(void);
void ble_kb_get_status(ble_status_t *out);
bool ble_kb_connected(void);
/* Input reports; return false when no host can receive them. */
bool ble_kb_keyboard_report(uint8_t mods, const uint8_t keys[6]);
bool ble_kb_consumer_report(uint16_t usage);
