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

Use Espressif ESP-IDF **5.5.x** with the matching toolchain. The `mdns` component is fetched by the ESP-IDF Component Manager. The project is based on the ESP-IDF 5.5 HTTPS server API.

```bash
idf.py --version
idf.py set-target esp32
idf.py menuconfig
```

Under **Relay controller configuration**, set Wi-Fi SSID/password and the hostname. Then generate a self-signed ECDSA P-256 certificate whose SAN includes `DNS:esp-relay.local` (or your chosen hostname):

```bash
./tools/generate-cert.sh esp-relay.local
```

The script writes `main/main/certs/server.crt` and `main/certs/server.key`. Protect the private key; it is embedded into the firmware image. Do not commit real private keys to a public repository.

Build and flash:

```bash
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

If you use another serial device, replace `/dev/ttyUSB0`.

## Provisioning the API token

Generate a 256-bit token on a trusted workstation:

```bash
openssl rand -hex 32
```

On first boot there is no token. The relay outputs remain OFF and all relay endpoints reject requests. The only functional API endpoint is token provisioning:

```bash
curl --cacert main/main/certs/server.crt \
  -H 'Content-Type: application/json' \
  -d '{"new_token":"PASTE_64_HEX_CHARACTERS_HERE"}' \
  https://esp-relay.local/api/v1/auth/token
```

Once provisioned, the same endpoint requires the current token:

```bash
curl --cacert main/main/certs/server.crt \
  -H 'Authorization: Bearer OLD_TOKEN' \
  -H 'Content-Type: application/json' \
  -d '{"new_token":"NEW_64_HEX_CHARACTERS"}' \
  https://esp-relay.local/api/v1/auth/token
```

The token is stored in NVS and survives resets and normal firmware updates that preserve NVS. A full flash erase or NVS erase removes it. NVS encryption/flash encryption is not enabled by this baseline; physical flash extraction is therefore outside the protection provided by HTTPS and the token.

## API

All endpoints except initial token provisioning require `Authorization: Bearer TOKEN`.

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/v1/relays` | Read all relay states |
| GET | `/api/v1/relays/1` | Read relay 1 |
| PUT | `/api/v1/relays/1` | Set relay state using `{"state":"on"}` or `{"state":"off"}` |
| POST | `/api/v1/relays/1/toggle` | Toggle relay 1 |
| POST | `/api/v1/auth/token` | Provision or rotate token |

Example:

```bash
curl --cacert main/main/certs/server.crt -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -X PUT \
  -d '{"state":"on"}' https://esp-relay.local/api/v1/relays/3
```

Read states:

```bash
curl --cacert main/main/certs/server.crt -H "Authorization: Bearer $TOKEN" \
  https://esp-relay.local/api/v1/relays
```

### IPv6 link-local

ESP32 creates a link-local IPv6 address and logs it. To connect from Linux, use the interface scope (replace `wlan0` and the address):

```bash
curl --interface wlan0 --cacert main/main/certs/server.crt \
  -H "Authorization: Bearer $TOKEN" \
  'https://[fe80::1234:5678:abcd:ef01%25wlan0]/api/v1/relays'
```

mDNS name resolution is typically available as `esp-relay.local` on a local link. IPv6 link-local URLs require an interface scope and certificate name verification still expects the DNS SAN; use the hostname with an IPv6-capable resolver/client where possible.

## Important implementation notes / known limitations

- This baseline uses HTTPS with a self-signed ECDSA P-256 certificate and TLS 1.2. The certificate is validated by clients using `--cacert`; it is not automatically trusted by clients.
- No mTLS. API authorization uses a 256-bit user-supplied token stored as a 64-character hexadecimal string in NVS.
- The unprovisioned endpoint intentionally permits the first client able to reach the device over the LAN to set the initial token. Perform first provisioning on a trusted, isolated LAN. There is no physical-presence gate in this version.
- The firmware stores relay state only in RAM and initializes all outputs OFF after reset. API reports commanded GPIO state, not measured relay contact state.
- No persistent relay-state restore, OTA, web UI, rate limiting, or encrypted NVS is included.
- This project has not been compiled against your local ESP-IDF installation or electrically tested against your exact relay board. Treat it as a code baseline, run the build, and bench-test with no load before deploying.

## Suggested next verification steps

1. Build with ESP-IDF 5.5.x and resolve any toolchain/component-version differences.
2. With the relay board disconnected, verify GPIO low/release behavior using a multimeter or logic analyzer.
3. Connect only the low-voltage relay control side and verify every channel stays OFF during power-up, reset, Wi-Fi loss, and firmware flashing.
4. Verify the input threshold and current at 3.3 V/open-drain against the actual relay board circuit.
5. Test token provisioning, rejection of missing/wrong tokens, token rotation, and persistence across power cycles.
6. Test DNS-SD/mDNS and IPv6 link-local from the intended client devices.
