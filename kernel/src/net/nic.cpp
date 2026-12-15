#include "include/net/nic.hpp"

static void (*_rx_cb)(const kos::common::uint8_t*, kos::common::uint32_t) = 0;
static bool (*_tx_fn)(const kos::common::uint8_t*, kos::common::uint32_t) = 0;
static kos::common::uint8_t _mac[6] = {0,0,0,0,0,0};
static uint8_t _original[6];
static bool (*_apply_mac)(const uint8_t[6]) = nullptr;

extern "C" {

void kos_nic_register_rx(void (*cb)(const kos::common::uint8_t* frame, kos::common::uint32_t len)) {
    _rx_cb = cb;
}

bool kos_nic_send_frame(const kos::common::uint8_t* frame, kos::common::uint32_t len) {
    if (_tx_fn) return _tx_fn(frame, len);
    return false;
}
void kos_nic_register_tx(bool (*txfn)(const kos::common::uint8_t* frame, kos::common::uint32_t len)) {
    _tx_fn = txfn;
}

void kos_nic_driver_rx(const kos::common::uint8_t* frame, kos::common::uint32_t len) {
    if (_rx_cb) _rx_cb(frame, len);
}

void kos_nic_register_mac(const uint8_t mac[6], bool (*apply)(const uint8_t[6])) {
    for (int i = 0; i < 6; ++i) _mac[i] = _original[i] = mac[i];
    _apply_mac = apply;
}

bool kos_nic_apply_mac(const uint8_t mac[6]) {
    uint8_t any = 0;
    for (int i = 0; i < 6; ++i) any |= mac[i];
    if (!any || (mac[0] & 1u) || !_apply_mac || !_apply_mac(mac)) return false;
    for (int i = 0; i < 6; ++i) _mac[i] = mac[i];
    return true;
}

bool kos_nic_get_mac(uint8_t mac_out[6]) {
    if (!_apply_mac) return false;
    for (int i = 0; i < 6; ++i) mac_out[i] = _mac[i];
    return true;
}

bool kos_nic_get_original_mac(uint8_t mac_out[6]) {
    if (!_apply_mac) return false;
    for (int i = 0; i < 6; ++i) mac_out[i] = _original[i];
    return true;
}

void kos_nic_format_mac(const uint8_t mac[6], char out[18]) {
    const char* hex = "0123456789abcdef";
    for (int i = 0; i < 6; ++i) {
        out[i * 3] = hex[mac[i] >> 4];
        out[i * 3 + 1] = hex[mac[i] & 15];
        if (i < 5) out[i * 3 + 2] = ':';
    }
    out[17] = 0;
}
}
