#include "sensors.h"

#include <math.h>
#include <string.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

#define I2C_TIMEOUT_MS 100
#define AHT20_ADDR 0x38
#define BMP280_ADDR_LOW 0x76
#define BMP280_ADDR_HIGH 0x77

typedef struct
{
    uint16_t dig_t1;
    int16_t dig_t2;
    int16_t dig_t3;
    uint16_t dig_p1;
    int16_t dig_p2;
    int16_t dig_p3;
    int16_t dig_p4;
    int16_t dig_p5;
    int16_t dig_p6;
    int16_t dig_p7;
    int16_t dig_p8;
    int16_t dig_p9;
} bmp280_calibration_t;

static const char *TAG = "sensors";
static i2c_master_bus_handle_t i2c_bus;
static i2c_master_dev_handle_t aht20_device;
static i2c_master_dev_handle_t bmp280_device;
static bmp280_calibration_t bmp280_cal;
static SemaphoreHandle_t sensor_lock;

static uint16_t read_u16_le(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static int16_t read_s16_le(const uint8_t *data)
{
    return (int16_t)read_u16_le(data);
}

static esp_err_t add_device(uint16_t address, i2c_master_dev_handle_t *device)
{
    i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = 100000,
        .scl_wait_us = 0,
        .flags = {0}};
    return i2c_master_bus_add_device(i2c_bus, &config, device);
}

static esp_err_t bmp280_read_register(i2c_master_dev_handle_t device,
                                      uint8_t reg, uint8_t *data, size_t length)
{
    return i2c_master_transmit_receive(device, &reg, 1, data, length, I2C_TIMEOUT_MS);
}

static esp_err_t bmp280_write_register(i2c_master_dev_handle_t device,
                                       uint8_t reg, uint8_t value)
{
    uint8_t data[2] = {reg, value};
    return i2c_master_transmit(device, data, sizeof(data), I2C_TIMEOUT_MS);
}

static bool bmp280_initialize(void)
{
    uint8_t chip_id;
    uint8_t raw[24];
    uint16_t address;

    for (size_t i = 0; i < 2; ++i)
    {
        address = i == 0 ? BMP280_ADDR_HIGH : BMP280_ADDR_LOW;
        if (add_device(address, &bmp280_device) != ESP_OK)
            continue;
        if (bmp280_read_register(bmp280_device, 0xd0, &chip_id, 1) == ESP_OK &&
            chip_id == 0x58)
        {
            break;
        }
        i2c_master_bus_rm_device(bmp280_device);
        bmp280_device = NULL;
    }

    if (!bmp280_device)
    {
        ESP_LOGW(TAG, "BMP280 not found at 0x76 or 0x77");
        return false;
    }

    if (bmp280_read_register(bmp280_device, 0x88, raw, sizeof(raw)) != ESP_OK ||
        bmp280_write_register(bmp280_device, 0xf4, 0x00) != ESP_OK ||
        bmp280_write_register(bmp280_device, 0xf5, 0x00) != ESP_OK)
    {
        ESP_LOGW(TAG, "BMP280 calibration/configuration failed");
        return false;
    }

    bmp280_cal.dig_t1 = read_u16_le(&raw[0]);
    bmp280_cal.dig_t2 = read_s16_le(&raw[2]);
    bmp280_cal.dig_t3 = read_s16_le(&raw[4]);
    bmp280_cal.dig_p1 = read_u16_le(&raw[6]);
    bmp280_cal.dig_p2 = read_s16_le(&raw[8]);
    bmp280_cal.dig_p3 = read_s16_le(&raw[10]);
    bmp280_cal.dig_p4 = read_s16_le(&raw[12]);
    bmp280_cal.dig_p5 = read_s16_le(&raw[14]);
    bmp280_cal.dig_p6 = read_s16_le(&raw[16]);
    bmp280_cal.dig_p7 = read_s16_le(&raw[18]);
    bmp280_cal.dig_p8 = read_s16_le(&raw[20]);
    bmp280_cal.dig_p9 = read_s16_le(&raw[22]);
    return bmp280_cal.dig_p1 != 0;
}

static esp_err_t aht20_initialize(void)
{
    uint8_t status;
    const uint8_t init_command[3] = {0xbe, 0x08, 0x00};

    vTaskDelay(pdMS_TO_TICKS(40));
    esp_err_t err = i2c_master_receive(aht20_device, &status, 1, I2C_TIMEOUT_MS);
    if (err != ESP_OK)
        return err;
    if ((status & 0x08) != 0)
        return ESP_OK;

    err = i2c_master_transmit(aht20_device, init_command, sizeof(init_command), I2C_TIMEOUT_MS);
    if (err != ESP_OK)
        return err;
    vTaskDelay(pdMS_TO_TICKS(10));
    err = i2c_master_receive(aht20_device, &status, 1, I2C_TIMEOUT_MS);
    if (err != ESP_OK)
        return err;
    return (status & 0x08) ? ESP_OK : ESP_FAIL;
}

static esp_err_t aht20_read(double *temperature, double *humidity)
{
    const uint8_t measure_command[3] = {0xac, 0x33, 0x00};
    uint8_t data[7];
    uint32_t raw_humidity;
    uint32_t raw_temperature;

    esp_err_t err = i2c_master_transmit(aht20_device, measure_command,
                                        sizeof(measure_command), I2C_TIMEOUT_MS);
    if (err != ESP_OK)
        return err;
    vTaskDelay(pdMS_TO_TICKS(80));
    err = i2c_master_receive(aht20_device, data, sizeof(data), I2C_TIMEOUT_MS);
    if (err != ESP_OK)
        return err;
    if (data[0] & 0x80)
        return ESP_ERR_NOT_FINISHED;

    raw_humidity = ((uint32_t)data[1] << 12) |
                   ((uint32_t)data[2] << 4) |
                   ((uint32_t)data[3] >> 4);
    raw_temperature = (((uint32_t)data[3] & 0x0f) << 16) |
                      ((uint32_t)data[4] << 8) |
                      (uint32_t)data[5];
    *humidity = (double)raw_humidity * 100.0 / 1048576.0;
    *temperature = (double)raw_temperature * 200.0 / 1048576.0 - 50.0;

    if (!isfinite(*temperature) || !isfinite(*humidity) ||
        *temperature < -40.0 || *temperature > 85.0 ||
        *humidity < 0.0 || *humidity > 100.0)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static esp_err_t bmp280_read(double *temperature, double *pressure)
{
    uint8_t raw[6];
    int32_t adc_p;
    int32_t adc_t;
    double var1;
    double var2;
    double t_fine;
    double pressure_value;

    esp_err_t err = bmp280_write_register(bmp280_device, 0xf4, 0x25);
    if (err != ESP_OK)
        return err;
    vTaskDelay(pdMS_TO_TICKS(20));
    err = bmp280_read_register(bmp280_device, 0xf7, raw, sizeof(raw));
    if (err != ESP_OK)
        return err;

    adc_p = ((int32_t)raw[0] << 12) |
            ((int32_t)raw[1] << 4) |
            ((int32_t)raw[2] >> 4);
    adc_t = ((int32_t)raw[3] << 12) |
            ((int32_t)raw[4] << 4) |
            ((int32_t)raw[5] >> 4);
    if (adc_t == 0x80000 || adc_p == 0x80000)
        return ESP_ERR_NOT_FOUND;

    var1 = ((double)adc_t / 16384.0 - (double)bmp280_cal.dig_t1 / 1024.0) *
           (double)bmp280_cal.dig_t2;
    var2 = (((double)adc_t / 131072.0 - (double)bmp280_cal.dig_t1 / 8192.0) *
            ((double)adc_t / 131072.0 - (double)bmp280_cal.dig_t1 / 8192.0)) *
           (double)bmp280_cal.dig_t3;
    t_fine = var1 + var2;
    *temperature = t_fine / 5120.0;

    var1 = t_fine / 2.0 - 64000.0;
    var2 = var1 * var1 * (double)bmp280_cal.dig_p6 / 32768.0;
    var2 += var1 * (double)bmp280_cal.dig_p5 * 2.0;
    var2 = var2 / 4.0 + (double)bmp280_cal.dig_p4 * 65536.0;

    var1 = ((double)bmp280_cal.dig_p3 * var1 * var1 / 524288.0 +
            (double)bmp280_cal.dig_p2 * var1) /
           524288.0;
    var1 = (1.0 + var1 / 32768.0) * (double)bmp280_cal.dig_p1;
    if (var1 == 0.0)
        return ESP_ERR_INVALID_RESPONSE;

    pressure_value =
        (1048576.0 - (double)adc_p - var2 / 4096.0) * 6250.0 / var1;
    var1 = (double)bmp280_cal.dig_p9 * pressure_value * pressure_value /
           2147483648.0;
    var2 = pressure_value * (double)bmp280_cal.dig_p8 / 32768.0;
    pressure_value += (var1 + var2 + (double)bmp280_cal.dig_p7) / 16.0;
    *pressure = pressure_value / 100.0;

    if (!isfinite(*temperature) || !isfinite(*pressure) ||
        *temperature < -40.0 || *temperature > 85.0 ||
        *pressure < 300.0 || *pressure > 1200.0)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t sensors_init(void)
{
    sensor_lock = xSemaphoreCreateMutex();
    if (!sensor_lock)
        return ESP_ERR_NO_MEM;

    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = (gpio_num_t)CONFIG_RELAY_I2C_SDA,
        .scl_io_num = (gpio_num_t)CONFIG_RELAY_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {.enable_internal_pullup = true}};
    esp_err_t err = i2c_new_master_bus(&bus_config, &i2c_bus);
    if (err != ESP_OK)
        return err;

    err = add_device(AHT20_ADDR, &aht20_device);
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "AHT20 not found at 0x38");
    }
    else if (aht20_initialize() != ESP_OK)
    {
        ESP_LOGW(TAG, "AHT20 initialization failed");
    }
    else
    {
        ESP_LOGI(TAG, "AHT20 initialized at 0x38");
    }

    if (bmp280_initialize())
    {
        ESP_LOGI(TAG, "BMP280 initialized");
    }
    return ESP_OK;
}

esp_err_t sensors_read(aht20_reading_t *aht20, bmp280_reading_t *bmp280)
{
    if (!aht20 || !bmp280)
        return ESP_ERR_INVALID_ARG;
    memset(aht20, 0, sizeof(*aht20));
    memset(bmp280, 0, sizeof(*bmp280));
    if (!sensor_lock)
        return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(sensor_lock, portMAX_DELAY);
    if (aht20_device)
    {
        aht20->available = true;
        aht20->readable = aht20_initialize() == ESP_OK &&
                          aht20_read(&aht20->temperature,
                                     &aht20->humidity) == ESP_OK;
    }
    if (bmp280_device)
    {
        bmp280->available = true;
        bmp280->readable = bmp280_read(&bmp280->temperature,
                                       &bmp280->pressure) == ESP_OK;
    }
    xSemaphoreGive(sensor_lock);
    return ESP_OK;
}
