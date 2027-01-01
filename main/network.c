#include "network.h"
#include <string.h>
#include <strings.h>
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "esp_sntp.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <sys/select.h>
#include <time.h>
#include <sys/time.h>

static const char *TAG = "network";
static esp_netif_t *sta_netif;
static TaskHandle_t llmnr_task_handle;
static bool sntp_initialized;
static bool sntp_synchronized;
static bool wifi_connected;

static void sntp_sync_notification(struct timeval *tv)
{
    (void)tv;
    sntp_synchronized = true;
    time_t now = time(NULL);
    struct tm timeinfo;
    localtime_r(&now, &timeinfo);
    char time_string[64];
    strftime(time_string, sizeof(time_string), "%Y-%m-%dT%H:%M:%S%z", &timeinfo);
    ESP_LOGI(TAG, "NTP time synchronized: %s", time_string);
}

static void sntp_start(void)
{
    setenv("TZ", CONFIG_RELAY_TIMEZONE, 1);
    tzset();

    if (!sntp_initialized) {
        esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, CONFIG_RELAY_SNTP_SERVER);
        esp_sntp_set_sync_mode(SNTP_SYNC_MODE_IMMED);
        esp_sntp_set_time_sync_notification_cb(sntp_sync_notification);
        esp_sntp_init();
        sntp_initialized = true;
        ESP_LOGI(TAG, "NTP synchronization started with %s",
                 CONFIG_RELAY_SNTP_SERVER);
    } else {
        esp_sntp_restart();
        ESP_LOGI(TAG, "NTP synchronization restarted");
    }
}

bool network_time_synced(void)
{
    return sntp_synchronized;
}

#define LLMNR_PORT 5355
#define LLMNR_BUFFER_SIZE 512

static bool llmnr_name_matches(const char *name)
{
    if (!name)
        return false;
    size_t name_len = strlen(name);
    size_t configured_len = strlen(CONFIG_RELAY_HOSTNAME);
    if (name_len == configured_len + 1 && name[name_len - 1] == '.')
    {
        --name_len;
    }
    return name_len == configured_len &&
           strncasecmp(name, CONFIG_RELAY_HOSTNAME, configured_len) == 0;
}

static bool llmnr_parse_question(const uint8_t *packet, size_t packet_len,
                                 char *name, size_t name_size,
                                 uint16_t *qtype)
{
    if (packet_len < 12)
        return false;
    uint16_t qdcount = ((uint16_t)packet[4] << 8) | packet[5];
    if (qdcount != 1)
        return false;

    size_t offset = 12;
    size_t name_offset = 0;
    name[0] = '\0';
    while (offset < packet_len)
    {
        uint8_t label_len = packet[offset++];
        if (label_len == 0)
            break;
        if ((label_len & 0xc0) != 0 || label_len > 63 ||
            offset + label_len > packet_len ||
            name_offset + label_len + 1 > name_size)
        {
            return false;
        }
        if (name_offset > 0)
            name[name_offset++] = '.';
        memcpy(name + name_offset, packet + offset, label_len);
        name_offset += label_len;
        name[name_offset] = '\0';
        offset += label_len;
    }
    if (offset + 4 > packet_len)
        return false;

    *qtype = ((uint16_t)packet[offset] << 8) | packet[offset + 1];
    uint16_t qclass = ((uint16_t)packet[offset + 2] << 8) | packet[offset + 3];
    return qclass == 1 && llmnr_name_matches(name);
}

static size_t llmnr_question_length(const uint8_t *packet, size_t packet_len)
{
    size_t offset = 12;
    while (offset < packet_len)
    {
        uint8_t label_len = packet[offset++];
        if (label_len == 0)
            break;
        if ((label_len & 0xc0) != 0 || label_len > 63 ||
            offset + label_len > packet_len)
        {
            return 0;
        }
        offset += label_len;
    }
    if (offset + 4 > packet_len)
        return 0;
    return offset + 4;
}

static void llmnr_append_answer(uint8_t *response, size_t *response_len,
                                const uint8_t *packet, size_t packet_len,
                                uint16_t qtype)
{
    size_t question_end = 12;
    while (question_end < packet_len)
    {
        uint8_t label_len = packet[question_end++];
        if (label_len == 0)
            break;
        if (label_len > 63 || question_end + label_len > packet_len)
            return;
        question_end += label_len;
    }
    if (question_end + 4 > packet_len)
        return;
    question_end += 4;
    if (question_end > 12 + LLMNR_BUFFER_SIZE - 20)
        return;

    memcpy(response + 12, packet + 12, question_end - 12);
    size_t answer_offset = question_end;

    uint16_t answer_count = 0;

    if (qtype == 1 || qtype == 255)
    {
        esp_netif_ip_info_t ip_info;
        if (esp_netif_get_ip_info(sta_netif, &ip_info) != ESP_OK ||
            ip_info.ip.addr == 0)
        {
            ip_info.ip.addr = 0;
        }
        else
        {
            response[answer_offset++] = 0xc0;
            response[answer_offset++] = 0x0c;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x01;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x01;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 30;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x04;
            response[answer_offset++] = esp_ip4_addr1(&ip_info.ip);
            response[answer_offset++] = esp_ip4_addr2(&ip_info.ip);
            response[answer_offset++] = esp_ip4_addr3(&ip_info.ip);
            response[answer_offset++] = esp_ip4_addr4(&ip_info.ip);
            ++answer_count;
        }
    }

    if (qtype == 28 || qtype == 255)
    {
        esp_ip6_addr_t ip6;
        if (esp_netif_get_ip6_linklocal(sta_netif, &ip6) != ESP_OK)
        {
            ip6.addr[0] = 0;
            ip6.addr[1] = 0;
            ip6.addr[2] = 0;
            ip6.addr[3] = 0;
        }
        else
        {
            response[answer_offset++] = 0xc0;
            response[answer_offset++] = 0x0c;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x1c;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x01;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 30;
            response[answer_offset++] = 0x00;
            response[answer_offset++] = 0x10;
            uint16_t blocks[] = {
                ESP_IP6_ADDR_BLOCK1(&ip6), ESP_IP6_ADDR_BLOCK2(&ip6),
                ESP_IP6_ADDR_BLOCK3(&ip6), ESP_IP6_ADDR_BLOCK4(&ip6),
                ESP_IP6_ADDR_BLOCK5(&ip6), ESP_IP6_ADDR_BLOCK6(&ip6),
                ESP_IP6_ADDR_BLOCK7(&ip6), ESP_IP6_ADDR_BLOCK8(&ip6)};
            for (size_t i = 0; i < 8; ++i)
            {
                uint16_t block = htons(blocks[i]);
                memcpy(response + answer_offset, &block, 2);
                answer_offset += 2;
            }
            ++answer_count;
        }
    }

    if (qtype != 1 && qtype != 28 && qtype != 255)
    {
        return;
    }

    response[6] = (uint8_t)(answer_count >> 8);
    response[7] = (uint8_t)answer_count;
    if (answer_count == 0)
        return;
    *response_len = answer_offset;
}

static void llmnr_handle_packet(int socket_fd, const uint8_t *packet,
                                size_t packet_len,
                                const struct sockaddr_storage *source)
{
    if (packet_len < 12 || (packet[2] & 0x80) != 0)
        return;

    char name[128];
    uint16_t qtype;
    if (!llmnr_parse_question(packet, packet_len, name, sizeof(name), &qtype))
        return;

    uint8_t response[LLMNR_BUFFER_SIZE];
    memcpy(response, packet, 12);
    response[2] = 0x84;
    response[3] = 0x00;
    response[4] = 0x00;
    response[5] = 1;
    response[6] = 0x00;
    response[7] = 0;
    response[8] = 0x00;
    response[9] = 0x00;
    response[10] = 0x00;
    response[11] = 0x00;

    size_t response_len = 0;
    if (qtype == 1 || qtype == 28 || qtype == 255)
    {
        llmnr_append_answer(response, &response_len, packet, packet_len, qtype);
        if (response_len == 0)
            return;
    }
    else
    {
        size_t question_len = llmnr_question_length(packet, packet_len);
        if (question_len == 0)
            return;
        memcpy(response + 12, packet + 12, question_len - 12);
        response_len = question_len;
    }

    if (source->ss_family == AF_INET)
    {
        const struct sockaddr_in *source4 = (const struct sockaddr_in *)source;
        sendto(socket_fd, response, response_len, 0,
               (const struct sockaddr *)source4, sizeof(*source4));
    }
    else if (source->ss_family == AF_INET6)
    {
        const struct sockaddr_in6 *source6 = (const struct sockaddr_in6 *)source;
        sendto(socket_fd, response, response_len, 0,
               (const struct sockaddr *)source6, sizeof(*source6));
    }
}

static void llmnr_task(void *arg)
{
    (void)arg;
    int sockets[2] = {-1, -1};
    uint8_t packet[LLMNR_BUFFER_SIZE];

    sockets[0] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sockets[0] >= 0)
    {
        int reuse = 1;
        setsockopt(sockets[0], SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        struct sockaddr_in address = {
            .sin_family = AF_INET,
            .sin_port = htons(LLMNR_PORT),
            .sin_addr.s_addr = htonl(INADDR_ANY)};
        if (bind(sockets[0], (struct sockaddr *)&address, sizeof(address)) == 0)
        {
            struct ip_mreq membership = {
                .imr_multiaddr.s_addr = inet_addr("224.0.0.252"),
                .imr_interface.s_addr = htonl(INADDR_ANY)};
            if (setsockopt(sockets[0], IPPROTO_IP, IP_ADD_MEMBERSHIP,
                           &membership, sizeof(membership)) < 0)
            {
                ESP_LOGW(TAG, "IPv4 LLMNR multicast membership failed");
            }
        }
        else
        {
            close(sockets[0]);
            sockets[0] = -1;
        }
    }

    sockets[1] = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (sockets[1] >= 0)
    {
        int reuse = 1;
        int v6_only = 1;
        setsockopt(sockets[1], SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        setsockopt(sockets[1], IPPROTO_IPV6, IPV6_V6ONLY, &v6_only, sizeof(v6_only));
        struct sockaddr_in6 address = {
            .sin6_family = AF_INET6,
            .sin6_port = htons(LLMNR_PORT)};
        address.sin6_addr = in6addr_any;
        if (bind(sockets[1], (struct sockaddr *)&address, sizeof(address)) == 0)
        {
            struct ipv6_mreq membership = {0};
            inet_pton(AF_INET6, "ff02::1:3", &membership.ipv6mr_multiaddr);
            membership.ipv6mr_interface =
                esp_netif_get_netif_impl_index(sta_netif);
            if (setsockopt(sockets[1], IPPROTO_IPV6, IPV6_JOIN_GROUP,
                           &membership, sizeof(membership)) < 0)
            {
                ESP_LOGW(TAG, "IPv6 LLMNR multicast membership failed");
            }
        }
        else
        {
            close(sockets[1]);
            sockets[1] = -1;
        }
    }

    if (sockets[0] < 0 && sockets[1] < 0)
    {
        ESP_LOGE(TAG, "LLMNR responder could not start");
        llmnr_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "LLMNR responder listening for %s", CONFIG_RELAY_HOSTNAME);
    while (true)
    {
        fd_set read_fds;
        FD_ZERO(&read_fds);
        int max_fd = -1;
        for (size_t i = 0; i < 2; ++i)
        {
            if (sockets[i] >= 0)
            {
                FD_SET(sockets[i], &read_fds);
                if (sockets[i] > max_fd)
                    max_fd = sockets[i];
            }
        }
        if (select(max_fd + 1, &read_fds, NULL, NULL, NULL) > 0)
        {
            for (size_t i = 0; i < 2; ++i)
            {
                if (sockets[i] < 0 || !FD_ISSET(sockets[i], &read_fds))
                    continue;
                struct sockaddr_storage source;
                socklen_t source_len = sizeof(source);
                ssize_t packet_len = recvfrom(sockets[i], packet, sizeof(packet), 0,
                                              (struct sockaddr *)&source, &source_len);
                if (packet_len > 0)
                {
                    llmnr_handle_packet(sockets[i], packet, (size_t)packet_len, &source);
                }
            }
        }
    }
}

static const char *wifi_authmode_name(wifi_auth_mode_t authmode)
{
    switch (authmode)
    {
    case WIFI_AUTH_OPEN:
        return "open";
    case WIFI_AUTH_WEP:
        return "wep";
    case WIFI_AUTH_WPA_PSK:
        return "wpa_psk";
    case WIFI_AUTH_WPA2_PSK:
        return "wpa2_psk";
    case WIFI_AUTH_WPA_WPA2_PSK:
        return "wpa_wpa2_psk";
    case WIFI_AUTH_WPA2_ENTERPRISE:
        return "wpa2_enterprise";
    case WIFI_AUTH_WPA3_PSK:
        return "wpa3_psk";
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return "wpa2_wpa3_psk";
    case WIFI_AUTH_WAPI_PSK:
        return "wapi_psk";
    default:
        return "unknown";
}
}

static const char *wifi_power_save_name(wifi_ps_type_t power_save)
{
    switch (power_save)
    {
    case WIFI_PS_NONE:
        return "none";
    case WIFI_PS_MIN_MODEM:
        return "minimum_modem";
    case WIFI_PS_MAX_MODEM:
        return "maximum_modem";
    default:
        return "unknown";
    }
}

static const char *wifi_country_code(void)
{
#if CONFIG_RELAY_WIFI_COUNTRY_US
    return "US";
#elif CONFIG_RELAY_WIFI_COUNTRY_CA
    return "CA";
#elif CONFIG_RELAY_WIFI_COUNTRY_MX
    return "MX";
#elif CONFIG_RELAY_WIFI_COUNTRY_BR
    return "BR";
#elif CONFIG_RELAY_WIFI_COUNTRY_GB
    return "GB";
#elif CONFIG_RELAY_WIFI_COUNTRY_DE
    return "DE";
#elif CONFIG_RELAY_WIFI_COUNTRY_PL
    return "PL";
#elif CONFIG_RELAY_WIFI_COUNTRY_FR
    return "FR";
#elif CONFIG_RELAY_WIFI_COUNTRY_ES
    return "ES";
#elif CONFIG_RELAY_WIFI_COUNTRY_IT
    return "IT";
#elif CONFIG_RELAY_WIFI_COUNTRY_NL
    return "NL";
#elif CONFIG_RELAY_WIFI_COUNTRY_BE
    return "BE";
#elif CONFIG_RELAY_WIFI_COUNTRY_AT
    return "AT";
#elif CONFIG_RELAY_WIFI_COUNTRY_CH
    return "CH";
#elif CONFIG_RELAY_WIFI_COUNTRY_CZ
    return "CZ";
#elif CONFIG_RELAY_WIFI_COUNTRY_DK
    return "DK";
#elif CONFIG_RELAY_WIFI_COUNTRY_FI
    return "FI";
#elif CONFIG_RELAY_WIFI_COUNTRY_IE
    return "IE";
#elif CONFIG_RELAY_WIFI_COUNTRY_NO
    return "NO";
#elif CONFIG_RELAY_WIFI_COUNTRY_PT
    return "PT";
#elif CONFIG_RELAY_WIFI_COUNTRY_SE
    return "SE";
#elif CONFIG_RELAY_WIFI_COUNTRY_AU
    return "AU";
#elif CONFIG_RELAY_WIFI_COUNTRY_NZ
    return "NZ";
#elif CONFIG_RELAY_WIFI_COUNTRY_CN
    return "CN";
#elif CONFIG_RELAY_WIFI_COUNTRY_IN
    return "IN";
#elif CONFIG_RELAY_WIFI_COUNTRY_JP
    return "JP";
#elif CONFIG_RELAY_WIFI_COUNTRY_KR
    return "KR";
#elif CONFIG_RELAY_WIFI_COUNTRY_SG
    return "SG";
#elif CONFIG_RELAY_WIFI_COUNTRY_ZA
    return "ZA";
#else
    return "01";
#endif
}

static void wifi_protocol_name(uint8_t protocol_flags, char *output, size_t size)
{
    if (!output || size == 0)
        return;
    output[0] = '\0';
    if (protocol_flags & WIFI_PROTOCOL_11B)
        strlcat(output, "802.11b", size);
    if (protocol_flags & WIFI_PROTOCOL_11G)
        strlcat(output, output[0] ? ",802.11g" : "802.11g", size);
    if (protocol_flags & WIFI_PROTOCOL_11N)
        strlcat(output, output[0] ? ",802.11n" : "802.11n", size);
    if (protocol_flags & WIFI_PROTOCOL_LR)
        strlcat(output, output[0] ? ",long_range" : "long_range", size);
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED)
    {
        wifi_connected = true;
        esp_err_t err = esp_netif_create_ip6_linklocal(sta_netif);
        if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED)
        {
            ESP_LOGW(TAG, "IPv6 link-local setup failed after Wi-Fi connect: %s",
                     esp_err_to_name(err));
        }
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        wifi_connected = false;
        ESP_LOGW(TAG, "Wi-Fi disconnected; reconnecting");
        esp_wifi_connect();
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "IPv4 address: " IPSTR, IP2STR(&event->ip_info.ip));
        sntp_synchronized = false;
        sntp_start();
        esp_err_t err = esp_netif_create_ip6_linklocal(sta_netif);
        if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED)
        {
            ESP_LOGW(TAG, "IPv6 link-local setup retry failed: %s",
                     esp_err_to_name(err));
        }
    }
    else if (base == IP_EVENT && id == IP_EVENT_GOT_IP6)
    {
        ip_event_got_ip6_t *event = (ip_event_got_ip6_t *)data;
        char address[INET6_ADDRSTRLEN];
        if (inet_ntop(AF_INET6, &event->ip6_info.ip, address, sizeof(address)))
        {
            ESP_LOGI(TAG, "IPv6 address: %s", address);
        }
    }
}

esp_err_t network_get_status(network_status_t *status)
{
    if (!status)
        return ESP_ERR_INVALID_ARG;
    memset(status, 0, sizeof(*status));
    status->connected = wifi_connected;

    if (esp_wifi_get_mac(WIFI_IF_STA, status->mac) != ESP_OK)
        memset(status->mac, 0, sizeof(status->mac));

    uint8_t protocol = 0;
    if (esp_wifi_get_protocol(WIFI_IF_STA, &protocol) == ESP_OK)
    {
        status->protocol_flags = protocol;
        wifi_protocol_name(protocol, status->protocol, sizeof(status->protocol));
    }

    wifi_ps_type_t power_save = WIFI_PS_NONE;
    if (esp_wifi_get_ps(&power_save) == ESP_OK)
        strlcpy(status->power_save, wifi_power_save_name(power_save),
                sizeof(status->power_save));

    int8_t max_tx_power = 0;
    if (esp_wifi_get_max_tx_power(&max_tx_power) == ESP_OK)
        status->max_tx_power_quarter_dbm = max_tx_power;

    wifi_country_t country;
    if (esp_wifi_get_country(&country) == ESP_OK)
    {
        strlcpy(status->country, (const char *)country.cc,
                sizeof(status->country));
        status->country_channel_start = country.schan;
        status->country_channel_count = country.nchan;
    }

    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK)
    {
        memcpy(status->ssid, ap_info.ssid, sizeof(status->ssid) - 1);
        status->ssid[sizeof(status->ssid) - 1] = '\0';
        memcpy(status->bssid, ap_info.bssid, sizeof(status->bssid));
        status->bssid_valid = true;
        status->channel = ap_info.primary;
        status->rssi = ap_info.rssi;
        status->bandwidth_mhz = ap_info.second == WIFI_SECOND_CHAN_NONE ? 20 : 40;
        strlcpy(status->authmode, wifi_authmode_name(ap_info.authmode),
                sizeof(status->authmode));
    }

    if (sta_netif)
    {
        status->interface_up = esp_netif_is_netif_up(sta_netif);

        const char *hostname = NULL;
        if (esp_netif_get_hostname(sta_netif, &hostname) == ESP_OK && hostname)
            strlcpy(status->hostname, hostname, sizeof(status->hostname));
        else
            strlcpy(status->hostname, CONFIG_RELAY_HOSTNAME,
                    sizeof(status->hostname));

        uint16_t mtu = 0;
        if (esp_netif_get_mtu(sta_netif, &mtu) == ESP_OK)
            status->mtu = mtu;

        esp_netif_ip_info_t ip_info;
        if (esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK)
        {
            esp_ip4addr_ntoa(&ip_info.ip, status->ipv4, sizeof(status->ipv4));
            esp_ip4addr_ntoa(&ip_info.gw, status->gateway, sizeof(status->gateway));
            esp_ip4addr_ntoa(&ip_info.netmask, status->netmask, sizeof(status->netmask));
        }

        esp_netif_dns_info_t dns;
        if (esp_netif_get_dns_info(sta_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK)
            esp_ip4addr_ntoa(&dns.ip.u_addr.ip4, status->primary_dns,
                             sizeof(status->primary_dns));
        if (esp_netif_get_dns_info(sta_netif, ESP_NETIF_DNS_BACKUP, &dns) == ESP_OK)
            esp_ip4addr_ntoa(&dns.ip.u_addr.ip4, status->secondary_dns,
                             sizeof(status->secondary_dns));

        esp_ip6_addr_t ip6;
        if (esp_netif_get_ip6_linklocal(sta_netif, &ip6) == ESP_OK)
        {
            if (!inet_ntop(AF_INET6, &ip6, status->ipv6_link_local,
                           sizeof(status->ipv6_link_local)))
                status->ipv6_link_local[0] = '\0';
        }

    }
    return ESP_OK;
}

esp_err_t network_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta_netif = esp_netif_create_default_wifi_sta();
    if (!sta_netif)
        return ESP_FAIL;
    esp_err_t hostname_err = esp_netif_set_hostname(
        sta_netif, CONFIG_RELAY_HOSTNAME);
    if (hostname_err != ESP_OK)
    {
        ESP_LOGW(TAG, "Failed to set network hostname to %s: %s",
                 CONFIG_RELAY_HOSTNAME, esp_err_to_name(hostname_err));
    }

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    const char *country_code = wifi_country_code();
    esp_err_t country_err = esp_wifi_set_country_code(country_code, true);
    if (country_err != ESP_OK)
    {
        ESP_LOGW(TAG, "Failed to set Wi-Fi country code %s: %s",
                 country_code, esp_err_to_name(country_err));
    }
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6, &event_handler, NULL));

    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, CONFIG_RELAY_WIFI_SSID, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, CONFIG_RELAY_WIFI_PASSWORD, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    if (xTaskCreate(llmnr_task, "llmnr", 4096, NULL, 5,
                    &llmnr_task_handle) != pdPASS)
    {
        ESP_LOGW(TAG, "Failed to start LLMNR responder");
    }
    return ESP_OK;
}
