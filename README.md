# ESP32 Relay Controller

ESP-IDF C project for an ESP32-WROOM-32 and an 8-channel active-low relay board. The project has been built and flashed with ESP-IDF 6.1.1 and should still be bench-tested electrically on the exact relay board before connecting a mains load.

## Hardware assumptions and safety

- Target: original ESP32 (ESP32-WROOM-32), **not** ESP32-S2/S3/C3 and not a WROVER/PSRAM module.
- Relay inputs are confirmed by measurement to be active-low and to turn OFF when the ESP32 pin is high impedance. The firmware uses open-drain outputs with internal pull-up and pull-down disabled: LOW = ON, released/high-Z = OFF.
- Relay board has its own suitable 5 V supply. Do not power eight relay coils from the ESP32 3V3 regulator. Establish the relay module's input reference/ground and optocoupler jumper arrangement from its actual schematic or measurements. Never assume optocoupler isolation is maintained when grounds are joined.
- Add external hardware biasing so every relay input is guaranteed OFF while the ESP32 is reset, unpowered, or booting. Firmware cannot control GPIO state before the chip starts. Verify that the relay board's own input circuitry provides this; otherwise add suitable pull-up resistors to the relay logic supply after checking input voltage/current.
- GPIO21 (SDA) and GPIO22 (SCL) are used for I2C sensors.
- GPIO16/17 are used here and are suitable for the pictured WROOM module; do not use this map unchanged on modules where those pins are occupied by PSRAM.
- Mains voltage is hazardous. Keep mains wiring enclosed, fused, strain-relieved, and separated from low-voltage circuitry. Have mains-side construction checked by a qualified person.

## Pin map

| Relay input | ESP32 GPIO |
|---|---:|
| IN1 | 16 |
| IN2 | 17 |
| IN3 | 18 |
| IN4 | 19 |
| IN5 | 23 |
| IN6 | 25 |
| IN7 | 26 |
| IN8 | 27 |
| I2C SDA | 21 |
| I2C SCL | 22 |

## Build requirements

Use Espressif ESP-IDF **6.1.1** or newer 6.x release with the matching toolchain. The cJSON component is fetched by the ESP-IDF Component Manager.

```bash
idf.py --version
idf.py set-target esp32
```

Generate a 256-bit API bearer token on a trusted workstation:

```bash
openssl rand -hex 32
```

Save this value outside the repository. Then run:

```bash
idf.py menuconfig
```

Under **Relay controller configuration**, set the Wi-Fi SSID/password, hostname,
Wi-Fi country code, and the 64-character API bearer token. The token is required
before building and flashing; it is not provisioned later through the network
API.

The Wi-Fi country setting is a predefined menuconfig choice. Use `01`
(world-safe) if unsure, or select the country where the device is operated.
For Poland, select `PL`.

Generate a self-signed ECDSA P-256 certificate whose SAN includes `DNS:esp32-relay` (or your chosen hostname):

```bash
./tools/generate-cert.sh esp32-relay
```

The script writes `main/certs/server.crt` and `main/certs/server.key`. Protect the private key; it is embedded into the firmware image. Do not commit real private keys to a public repository.

The default flash configuration is:

- BOYA flash chip detection enabled
- 4 MB flash size
- DIO flash mode
- 40 MHz flash frequency

These settings match the pictured ESP32 board and remove the generic-driver and 2 MB image-header warnings. If your module uses another flash chip or size, change the values under `Serial flasher config` and `Main Flash configuration` in `idf.py menuconfig`.

### Secret storage

No Wi-Fi password or API token needs to be added to a source file.

- **Wi-Fi SSID/password:** enter them under **Relay controller configuration** in `idf.py menuconfig`. ESP-IDF writes them to the untracked `sdkconfig` file. Do not add real values to `sdkconfig.defaults`, and do not commit `sdkconfig`.
- **API token:** generate a 64-character hexadecimal token and enter it under **Relay controller configuration** in `idf.py menuconfig`. It is written to the ignored `sdkconfig` file and embedded in the firmware build. Keep a copy in a password manager or secret file outside this repository.
- **Server private key:** generated in `main/certs/server.key`, excluded by `.gitignore`, and embedded into the firmware image. Back it up outside the repository if the certificate must remain unchanged.

`sdkconfig`, `sdkconfig.old`, `build/`, generated certificate/key files, and `managed_components/` are excluded by `.gitignore`.

### LLMNR name resolution

The firmware responds to bare-name LLMNR queries for the configured hostname, for example `esp32-relay`. It listens on UDP port 5355 for both IPv4 multicast `224.0.0.252` and IPv6 multicast `ff02::1:3`:

```bash
resolvectl query esp32-relay
```

LLMNR support may require `LLMNR=yes` in `/etc/systemd/resolved.conf` and a Linux network interface that permits multicast name resolution.

The LLMNR responder answers A and AAAA queries and returns a successful NODATA response for unsupported record types requested for the configured hostname. A trailing NXDOMAIN line from `host` may still come from its separate DNS search or fallback queries and does not change the resolved IPv4/IPv6 result.

### Certificate public-key pinning

The HTTPS certificate is self-signed and is not added to the system trust store. The client should instead pin the certificate's public key. After generating `main/certs/server.crt`, extract the public-key SHA-256 pin:

```bash
openssl x509 -in main/certs/server.crt -pubkey -noout \
  | openssl pkey -pubin -outform DER \
  | openssl dgst -sha256 -binary \
  | openssl base64 -A
```

The command prints a Base64 value. Store it without the line breaks in a shell variable:

```bash
PINNEDPUBKEY="sha256//$(openssl x509 -in main/certs/server.crt -pubkey -noout \
  | openssl pkey -pubin -outform DER \
  | openssl dgst -sha256 -binary \
  | openssl base64 -A)"
export PINNEDPUBKEY
export TOKEN='PASTE_64_HEX_CHARACTERS_HERE'
```

For a one-device setup, use the value printed by the extraction command instead of the example above. Replace the private key and regenerate the pin whenever `main/certs/server.key` or `main/certs/server.crt` is replaced.

An IP address or hostname can be used because `-k` disables normal certificate-name verification. Public-key pinning still verifies that the server presents the expected public key.

The configured LLMNR hostname can be used directly:

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" \
  -H "Authorization: Bearer $TOKEN" \
  https://esp32-relay/api/v1/relays
```

IPv4 uses the address displayed by the ESP32 or DHCP lease:

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" \
  -H "Authorization: Bearer $TOKEN" \
  https://192.168.55.138/api/v1/relays
```

IPv6 link-local uses the address logged by the ESP32 and the Linux interface name:

```bash
curl --interface enp4s0f3u2u3 \
  -k --pinnedpubkey "$PINNEDPUBKEY" \
  -H "Authorization: Bearer $TOKEN" \
  'https://[fe80::6a09:47ff:fe95:e7c4%25enp4s0f3u2u3]/api/v1/relays'
```

Build and flash:

```bash
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

If you use another serial device, replace `/dev/ttyUSB0`.

## Configuring the API token

Enter the 64-character hexadecimal value under **Relay controller configuration** in `idf.py menuconfig` before the first build. The relay outputs remain OFF and all relay endpoints reject requests when the token is missing or invalid. The token is not provisioned or changeable through the network API, preventing another device from claiming the controller during initialization.

To rotate the token, regenerate it, update the menuconfig setting, rebuild, and flash again. The firmware is the source of truth; there is no API token stored in NVS. Flash encryption is not enabled by this baseline, so physical flash extraction remains outside the protection provided by HTTPS and the bearer token.

## API

All relay endpoints require `Authorization: Bearer TOKEN`.

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/v1/relays` | Read all relay states |
| GET | `/api/v1/relays/1` | Read relay 1, or set it with `?state=on`/`?state=off` |
| Any method | `/api/v1/relays/1` | Set relay state using JSON or `?state=on`/`?state=off` |
| Any method | `/api/v1/relays/1/toggle` | Toggle relay 1 |

Relay responses include `duration_seconds` and `seconds_remaining`. An `on`
operation can be timed by adding `duration_seconds` to JSON or `duration` to
the query string:

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -X PUT \
  -d '{"state":"on","duration_seconds":30}' \
  https://esp32-relay/api/v1/relays/3
```

Query form:

```text
/api/v1/relays/3?state=on&duration=30
```

An `on` operation without a duration keeps the relay on indefinitely. An
`off` operation, or a timed relay being modified by another relay request,
cancels the timer immediately and applies the new state.

The sensor endpoint is public and does not require an Authorization header:

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/v1/sensors` | Read AHT20 and BMP280 values |

Example:

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" \
  https://esp32-relay/api/v1/sensors
```

Example response:

```json
{
  "aht20": {
    "host": "esp32-relay",
    "sensor_type_name": "aht20",
    "available": true,
    "readable": true,
    "temperature": 16.69,
    "humidity": 46.72
  },
  "bmp280": {
    "host": "esp32-relay",
    "sensor_type_name": "bmp280",
    "available": true,
    "readable": true,
    "temperature": 17.07,
    "pressure": 996.14
  },
  "success": true,
  "unix_time": 1767100000,
  "iso_time": "2026-12-30T15:00:00Z",
  "time_synced": true
}
```

The AHT20 uses address `0x38`. The BMP280 is detected at `0x76` or `0x77`. I2C is configured on SDA GPIO21 and SCL GPIO22 by default; external 3.3 V pull-up resistors are recommended for reliable operation.

The sensors response also includes network time:

```json
{
  "unix_time": 1767100000,
  "iso_time": "2026-12-30T15:00:00Z",
  "time_synced": true
}
```

The board status endpoint requires authentication:

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/v1/status` | Read board, memory, Wi-Fi, relay, sensor, and time status |

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  https://esp32-relay/api/v1/status
```

The status response includes chip and application details, uptime and reset
reason, free heap and largest free heap block, Wi-Fi RSSI/channel/BSSID/IP
addresses and DNS settings, Wi-Fi auth/protocol/power-save/country/transmit
power details, flash and chip features, all relay states and timed-release values,
and both sensor readings.

Configure the NTP/SNTP server and timezone under **Relay controller configuration** in `idf.py menuconfig`. The defaults are `pool.ntp.org` and `UTC0`. The ESP32 synchronizes time after obtaining an IPv4 address. SNTP then maintains the system clock, but it is lost after a power cycle until the network synchronizes again. Sensor responses include both Unix seconds and ISO-8601 UTC (`iso_time`, ending in `Z`).

The classic ESP32 has an internal RTC/calibrated timer, but it has no battery-backed RTC hardware for retaining calendar time while unpowered. It can be synchronized by SNTP; add an external I2C RTC such as DS3231 or PCF8563/PCF8523 if a timestamp must survive power loss or the ESP32 has no network after boot.

Example Telegraf HTTP input configuration:

```toml
[[inputs.http]]
  urls = ["https://esp32-relay/api/v1/sensors"]
  method = "GET"
  timeout = "5s"
  data_format = "json_v2"
  tls_insecure_skip_verify = true

  [[inputs.http.json_v2]]
    measurement_name = "Weather"

    [[inputs.http.json_v2.object]]
      path = "aht20"
      tags = ["host", "sensor_type_name"]
      [inputs.http.json_v2.object.fields]
        temperature = "float"
        humidity = "float"

    [[inputs.http.json_v2.object]]
      path = "bmp280"
      tags = ["host", "sensor_type_name"]
      [inputs.http.json_v2.object.fields]
        temperature = "float"
        pressure = "float"
```

Telegraf's HTTP input does not support curl public-key pinning. For an existing private certificate, enable `tls_insecure_skip_verify = true` or configure a trusted certificate through Telegraf's TLS options. Prefer certificate trust or a separate secure endpoint if Telegraf is exposed to untrusted networks.

The configured JSON fields produce the same dashboard-compatible metric names:

```text
Weather,host=esp32-relay,sensor_type_name=aht20 humidity=46.72,temperature=16.69
Weather,host=esp32-relay,sensor_type_name=bmp280 pressure=996.14,temperature=17.07
```

Example:

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -X PUT \
  -d '{"state":"on"}' https://esp32-relay/api/v1/relays/3
```

The same JSON body works with GET or POST:

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -X GET \
  -d '{"state":"on"}' https://esp32-relay/api/v1/relays/3

curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -X POST \
  -d '{"state":"off"}' https://esp32-relay/api/v1/relays/3
```

Relay state and toggle operations accept the requested methods while the bearer token is authenticated. `/toggle` accepts any HTTP method. Regular relay URLs accept `GET ?state=on|off`; JSON state changes also work with other HTTP methods:

```bash
# Set via GET query
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  'https://esp32-relay/api/v1/relays/3?state=on'

# Toggle with GET
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  https://esp32-relay/api/v1/relays/3/toggle

# Toggle with POST
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  -X POST https://esp32-relay/api/v1/relays/3/toggle

# Toggle with PUT
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  -X PUT https://esp32-relay/api/v1/relays/3/toggle
```

Read states:

```bash
curl -k --pinnedpubkey "$PINNEDPUBKEY" -H "Authorization: Bearer $TOKEN" \
  https://esp32-relay/api/v1/relays
```

### IPv6 link-local

ESP32 creates a link-local IPv6 address and logs it. To connect from Linux, use the interface scope (replace `wlan0` and the address):

```bash
curl --interface wlan0 -k --pinnedpubkey "$PINNEDPUBKEY" \
  -H "Authorization: Bearer $TOKEN" \
  'https://[fe80::1234:5678:abcd:ef01%25wlan0]/api/v1/relays'
```

The configured hostname is `esp32-relay`. IPv6 link-local URLs require an interface scope. Normal certificate-name verification is disabled with `-k`; public-key pinning verifies the server public key.

## Important implementation notes / known limitations

- This baseline uses HTTPS with a self-signed ECDSA P-256 certificate and TLS 1.3 only. Clients can use `-k --pinnedpubkey` for public-key pinning; the certificate is not automatically trusted by clients.
- No mTLS. API authorization uses a 256-bit menuconfig token stored as a 64-character hexadecimal string in the build configuration.
- Token rotation requires rebuilding and flashing the firmware; it is not supported through the network API.
- The firmware stores relay state only in RAM and initializes all outputs OFF after reset. API reports commanded GPIO state, not measured relay contact state.
- No persistent relay-state restore, OTA, web UI, or NVS-based application settings are included.
- NVS is initialized for the ESP-IDF Wi-Fi subsystem, but this application does not store its API token or sensor state in NVS.
- AHT20 and BMP280 measurements, UTC SNTP synchronization, LLMNR resolution, IPv4/IPv6 connectivity, and HTTPS public-key pinning have been verified on the target board.
- This project has been built and flashed with ESP-IDF 6.1.1 on the pictured classic ESP32 board. It still requires electrical bench-testing on the exact relay board before mains loads are connected.
