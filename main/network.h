#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#define NETWORK_MAX_SSID_LEN 33
#define NETWORK_MAX_ADDR_LEN 16
#define NETWORK_MAX_IPV6_LEN 40
#define NETWORK_MAX_HOSTNAME_LEN 33
#define NETWORK_MAX_COUNTRY_LEN 4

typedef struct
{
    bool connected;
    char ssid[NETWORK_MAX_SSID_LEN];
    uint8_t bssid[6];
    bool bssid_valid;
    uint8_t channel;
    int8_t rssi;
    uint8_t bandwidth_mhz;
    uint8_t mac[6];
    char ipv4[NETWORK_MAX_ADDR_LEN];
    char gateway[NETWORK_MAX_ADDR_LEN];
    char netmask[NETWORK_MAX_ADDR_LEN];
    char ipv6_link_local[NETWORK_MAX_IPV6_LEN];
    char hostname[NETWORK_MAX_HOSTNAME_LEN];
    char primary_dns[NETWORK_MAX_ADDR_LEN];
    char secondary_dns[NETWORK_MAX_ADDR_LEN];
    char country[NETWORK_MAX_COUNTRY_LEN];
    char authmode[16];
    char protocol[24];
    char power_save[16];
    uint8_t country_channel_start;
    uint8_t country_channel_count;
    uint8_t protocol_flags;
    int8_t max_tx_power_quarter_dbm;
    uint16_t mtu;
    bool interface_up;
} network_status_t;

esp_err_t network_start(void);
bool network_time_synced(void);
esp_err_t network_get_status(network_status_t *status);
