# ESP32 Relay Controller

ESP-IDF C project for an ESP32-WROOM-32 and an 8-channel active-low relay board. This is a first implementation baseline, intended to be built and bench-tested on the exact board/relay module before connecting any load.

## Hardware assumptions and safety

- Target: original ESP32 (ESP32-WROOM-32), **not** ESP32-S2/S3/C3 and not a WROVER/PSRAM module.
- Relay inputs are confirmed by measurement to be active-low and to turn OFF when the ESP32 pin is high impedance. The firmware uses open-drain outputs with internal pull-up and pull-down disabled: LOW = ON, released/high-Z = OFF.
- Relay board has its own suitable 5 V supply. Do not power eight relay coils from the ESP32 3V3 regulator. Establish the relay module's input reference/ground and optocoupler jumper arrangement from its actual schematic or measurements. Never assume optocoupler isolation is maintained when grounds are joined.
- Add external hardware biasing so every relay input is guaranteed OFF while the ESP32 is reset, unpowered, or booting. Firmware cannot control GPIO state before the chip starts. Verify that the relay board's own input circuitry provides this; otherwise add suitable pull-up resistors to the relay logic supply after checking input voltage/current.
- GPIO21 (SDA) and GPIO22 (SCL) are reserved for future I2C.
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
| Future I2C SDA | 21 (reserved) |
| Future I2C SCL | 22 (reserved) |

## Build requirements

Use Espressif ESP-IDF **6.1.1** or newer 6.x release with the matching toolchain. The `mdns` and cJSON components are fetched by the ESP-IDF Component Manager.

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

Under **Relay controller configuration**, set the Wi-Fi SSID/password, hostname, and the 64-character API bearer token. The token is required before building and flashing; it is not provisioned later through the network API.

Generate a self-signed ECDSA P-256 certificate whose SAN includes `DNS:esp32-relay` (or your chosen hostname):

```bash
./tools/generate-cert.sh esp32-relay
```

The script writes `main/certs/server.crt` and `main/certs/server.key`. Protect the private key; it is embedded into the firmware image. Do not commit real private keys to a public repository.

### Secret storage

No Wi-Fi password or API token needs to be added to a source file.

- **Wi-Fi SSID/password:** enter them under **Relay controller configuration** in `idf.py menuconfig`. ESP-IDF writes them to the untracked `sdkconfig` file. Do not add real values to `sdkconfig.defaults`, and do not commit `sdkconfig`.
- **API token:** generate a 64-character hexadecimal token and enter it under **Relay controller configuration** in `idf.py menuconfig`. It is written to the ignored `sdkconfig` file and embedded in the firmware build. Keep a copy in a password manager or secret file outside this repository.
- **Server private key:** generated in `main/certs/server.key`, excluded by `.gitignore`, and embedded into the firmware image. Back it up outside the repository if the certificate must remain unchanged.

`sdkconfig`, `sdkconfig.old`, `build/`, generated certificate/key files, and `managed_components/` are excluded by `.gitignore`.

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
| GET | `/api/v1/relays/1` | Read relay 1 |
| PUT | `/api/v1/relays/1` | Set relay state using `{"state":"on"}` or `{"state":"off"}` |
| POST | `/api/v1/relays/1/toggle` | Toggle relay 1 |

Example:

```bash
curl --cacert main/certs/server.crt -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -X PUT \
  -d '{"state":"on"}' https://esp32-relay/api/v1/relays/3
```

Read states:

```bash
curl --cacert main/certs/server.crt -H "Authorization: Bearer $TOKEN" \
  https://esp32-relay/api/v1/relays
```

### IPv6 link-local

ESP32 creates a link-local IPv6 address and logs it. To connect from Linux, use the interface scope (replace `wlan0` and the address):

```bash
curl --interface wlan0 --cacert main/certs/server.crt \
  -H "Authorization: Bearer $TOKEN" \
  'https://[fe80::1234:5678:abcd:ef01%25wlan0]/api/v1/relays'
```

The configured hostname is `esp32-relay`. IPv6 link-local URLs require an interface scope and certificate name verification must use a configured DNS SAN or an IP SAN that matches the URL.

## Important implementation notes / known limitations

- This baseline uses HTTPS with a self-signed ECDSA P-256 certificate and TLS 1.3 only. The certificate is validated by clients using `--cacert`; it is not automatically trusted by clients.
- No mTLS. API authorization uses a 256-bit menuconfig token stored as a 64-character hexadecimal string in the build configuration.
- Token rotation requires rebuilding and flashing the firmware; it is not supported through the network API.
- The firmware stores relay state only in RAM and initializes all outputs OFF after reset. API reports commanded GPIO state, not measured relay contact state.
- No persistent relay-state restore, OTA, web UI, rate limiting, or encrypted NVS is included.
- This project has not been compiled against your local ESP-IDF installation or electrically tested against your exact relay board. Treat it as a code baseline, run the build, and bench-test with no load before deploying.

## Suggested next verification steps

1. Build with ESP-IDF 6.1.1 and resolve any toolchain/component-version differences.
2. With the relay board disconnected, verify GPIO low/release behavior using a multimeter or logic analyzer.
3. Connect only the low-voltage relay control side and verify every channel stays OFF during power-up, reset, Wi-Fi loss, and firmware flashing.
4. Verify the input threshold and current at 3.3 V/open-drain against the actual relay board circuit.
5. Test rejection of missing, wrong, and malformed tokens, plus token rotation after rebuilding and flashing.
6. Test DNS-SD/mDNS and IPv6 link-local from the intended client devices.
