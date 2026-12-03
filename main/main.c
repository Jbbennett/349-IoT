#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mqtt_client.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define STM32_UART_PORT       UART_NUM_2
#define ESP_UART_TX_GPIO      GPIO_NUM_17
#define ESP_UART_RX_GPIO      GPIO_NUM_16
#define STM32_UART_BAUD       115200
#define UART_LINE_MAX         96
#define WIFI_MAX_RETRIES      10

#define WIFI_CONNECTED_BIT    BIT0
#define WIFI_FAILED_BIT       BIT1
#define SERVO_POSITION_MAX    1000
#define TELEMETRY_STALE_MS    3000
#define TELEMETRY_INTERVAL_MS 250

#if defined(CONFIG_SOLAR_TEST_MODE) && CONFIG_SOLAR_TEST_MODE
#define SOLAR_TEST_MODE_ENABLED 1
#else
#define SOLAR_TEST_MODE_ENABLED 0
#endif

static const char *TAG = "solar_tracker";
static EventGroupHandle_t wifi_event_group;
static int wifi_retry_count;
static esp_mqtt_client_handle_t mqtt_client;
static QueueHandle_t netlify_telemetry_queue;

typedef struct {
    uint32_t ldr[4];
    uint16_t elevation_position;
    uint16_t azimuth_position;
    uint64_t sample_count;
    int64_t received_at_ms;
    bool has_sample;
} telemetry_t;

static telemetry_t latest_telemetry;
static portMUX_TYPE telemetry_mux = portMUX_INITIALIZER_UNLOCKED;

static void copy_latest_telemetry(telemetry_t *snapshot)
{
    portENTER_CRITICAL(&telemetry_mux);
    *snapshot = latest_telemetry;
    portEXIT_CRITICAL(&telemetry_mux);
}

static int format_status_json(const telemetry_t *snapshot, char *buffer,
                              size_t buffer_size)
{
    const int64_t uptime_ms = esp_timer_get_time() / 1000;
    const bool online = snapshot->has_sample &&
        uptime_ms - snapshot->received_at_ms <= TELEMETRY_STALE_MS;
    const uint32_t elevation_tenths =
        ((uint32_t)snapshot->elevation_position * 1800 + 500) /
        SERVO_POSITION_MAX;
    const uint32_t azimuth_tenths =
        ((uint32_t)snapshot->azimuth_position * 1800 + 500) /
        SERVO_POSITION_MAX;

    return snprintf(
        buffer, buffer_size,
        "{\"ldr\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
        "],\"elevation_position\":%u,\"azimuth_position\":%u,"
        "\"elevation_deg\":%u.%u,\"azimuth_deg\":%u.%u,"
        "\"sample_count\":%" PRIu64 ",\"uptime_ms\":%" PRId64
        ",\"online\":%s,\"test_mode\":%s}",
        snapshot->ldr[0], snapshot->ldr[1], snapshot->ldr[2],
        snapshot->ldr[3], (unsigned)snapshot->elevation_position,
        (unsigned)snapshot->azimuth_position,
        (unsigned)(elevation_tenths / 10),
        (unsigned)(elevation_tenths % 10),
        (unsigned)(azimuth_tenths / 10),
        (unsigned)(azimuth_tenths % 10),
        snapshot->sample_count, uptime_ms, online ? "true" : "false",
        SOLAR_TEST_MODE_ENABLED ? "true" : "false");
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_ERROR_CHECK(esp_wifi_connect());
    } else if (event_base == WIFI_EVENT &&
               event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (wifi_retry_count < WIFI_MAX_RETRIES) {
            ++wifi_retry_count;
            ESP_LOGW(TAG, "Wi-Fi disconnected; retry %d/%d",
                     wifi_retry_count, WIFI_MAX_RETRIES);
            ESP_ERROR_CHECK(esp_wifi_connect());
        } else {
            xEventGroupSetBits(wifi_event_group, WIFI_FAILED_BIT);
        }
    } else if (event_base == IP_EVENT &&
               event_id == IP_EVENT_STA_GOT_IP) {
        wifi_retry_count = 0;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
        ESP_LOGI(TAG, "Wi-Fi connected; forwarding telemetry to Netlify");
    }
}

static void connect_wifi(void)
{
    const size_t ssid_len = strlen(CONFIG_SOLAR_WIFI_SSID);
    const size_t password_len = strlen(CONFIG_SOLAR_WIFI_PASSWORD);
    wifi_config_t wifi_config = {0};

    if (ssid_len == 0 || ssid_len >= sizeof(wifi_config.sta.ssid) ||
        password_len >= sizeof(wifi_config.sta.password)) {
        ESP_LOGE(TAG, "Set a valid Wi-Fi SSID and password in menuconfig");
        abort();
    }

    memcpy(wifi_config.sta.ssid, CONFIG_SOLAR_WIFI_SSID, ssid_len);
    memcpy(wifi_config.sta.password, CONFIG_SOLAR_WIFI_PASSWORD, password_len);

    wifi_event_group = xEventGroupCreate();
    if (wifi_event_group == NULL) {
        ESP_LOGE(TAG, "Could not create Wi-Fi event group");
        abort();
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    ESP_ERROR_CHECK(esp_event_handler_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(
        wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAILED_BIT,
        pdFALSE,
        pdFALSE,
        portMAX_DELAY);

    if ((bits & WIFI_CONNECTED_BIT) == 0) {
        ESP_LOGE(TAG, "Could not connect to Wi-Fi after %d attempts",
                 WIFI_MAX_RETRIES);
        abort();
    }
}

static void mqtt_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;
    (void)event_data;

    if (event_id == MQTT_EVENT_CONNECTED) {
        ESP_LOGI(TAG, "Connected to MQTT broker");
    } else if (event_id == MQTT_EVENT_DISCONNECTED) {
        ESP_LOGW(TAG, "Disconnected from MQTT broker; client will reconnect");
    } else if (event_id == MQTT_EVENT_ERROR) {
        ESP_LOGE(TAG, "MQTT client reported an error");
    }
}

static void start_mqtt(void)
{
    if (CONFIG_SOLAR_MQTT_URI[0] == '\0' ||
        CONFIG_SOLAR_MQTT_TOPIC[0] == '\0') {
        ESP_LOGI(TAG, "MQTT disabled; local dashboard remains available");
        return;
    }

    esp_mqtt_client_config_t mqtt_config = {
        .broker.address.uri = CONFIG_SOLAR_MQTT_URI,
    };

    if (CONFIG_SOLAR_MQTT_USERNAME[0] != '\0') {
        mqtt_config.credentials.username = CONFIG_SOLAR_MQTT_USERNAME;
    }
    if (CONFIG_SOLAR_MQTT_PASSWORD[0] != '\0') {
        mqtt_config.credentials.authentication.password =
            CONFIG_SOLAR_MQTT_PASSWORD;
    }

    mqtt_client = esp_mqtt_client_init(&mqtt_config);
    if (mqtt_client == NULL) {
        ESP_LOGE(TAG, "Could not initialize MQTT client");
        abort();
    }
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(
        mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL));
    ESP_ERROR_CHECK(esp_mqtt_client_start(mqtt_client));
}

static bool parse_sensor_line(char *line, uint32_t values[6])
{
    char *cursor = line;

    for (size_t i = 0; i < 6; ++i) {
        while (isspace((unsigned char)*cursor)) {
            ++cursor;
        }

        errno = 0;
        char *end = NULL;
        unsigned long value = strtoul(cursor, &end, 10);
        const unsigned long maximum = i < 4 ? 4095 : SERVO_POSITION_MAX;
        if (end == cursor || errno == ERANGE || value > maximum) {
            return false;
        }
        values[i] = (uint32_t)value;
        cursor = end;

        while (isspace((unsigned char)*cursor)) {
            ++cursor;
        }

        if (i < 5) {
            if (*cursor != ',') {
                return false;
            }
            ++cursor;
        } else if (*cursor != '\0') {
            return false;
        }
    }

    return true;
}

static void update_telemetry(const uint32_t values[6])
{
    const int64_t received_at_ms = esp_timer_get_time() / 1000;

    portENTER_CRITICAL(&telemetry_mux);
    memcpy(latest_telemetry.ldr, values, sizeof(latest_telemetry.ldr));
    latest_telemetry.elevation_position = (uint16_t)values[4];
    latest_telemetry.azimuth_position = (uint16_t)values[5];
    latest_telemetry.received_at_ms = received_at_ms;
    latest_telemetry.sample_count++;
    latest_telemetry.has_sample = true;
    portEXIT_CRITICAL(&telemetry_mux);
}

static void publish_sensor_values(void)
{
    telemetry_t snapshot;
    char payload[384];
    copy_latest_telemetry(&snapshot);
    const int payload_len =
        format_status_json(&snapshot, payload, sizeof(payload));

    if (payload_len < 0 || (size_t)payload_len >= sizeof(payload)) {
        ESP_LOGE(TAG, "Could not format MQTT telemetry payload");
        return;
    }

    if (mqtt_client != NULL) {
        const int message_id = esp_mqtt_client_enqueue(
            mqtt_client, CONFIG_SOLAR_MQTT_TOPIC, payload, payload_len,
            1, 0, true);
        if (message_id < 0) {
            ESP_LOGE(TAG, "Could not queue MQTT telemetry");
        }
    }

    if (CONFIG_SOLAR_NETLIFY_URL[0] != '\0') {
        if (netlify_telemetry_queue == NULL ||
            xQueueOverwrite(netlify_telemetry_queue, &snapshot) != pdPASS) {
            ESP_LOGE(TAG, "Could not queue Netlify telemetry");
        }
    }
}

static esp_http_client_handle_t create_netlify_http_client(void)
{
    const esp_http_client_config_t http_config = {
        .url = CONFIG_SOLAR_NETLIFY_URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 5000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_enable = true,
    };
    esp_http_client_handle_t http_client =
        esp_http_client_init(&http_config);
    if (http_client == NULL) {
        ESP_LOGE(TAG, "Could not initialize Netlify HTTP client");
        return NULL;
    }

    esp_err_t result = esp_http_client_set_header(
        http_client, "Content-Type", "application/json");
    if (result == ESP_OK) {
        char authorization[256];
        const int length = snprintf(
            authorization, sizeof(authorization),
            "Bearer %s", CONFIG_SOLAR_NETLIFY_SECRET);
        if (length < 0 || (size_t)length >= sizeof(authorization)) {
            ESP_LOGE(TAG, "Netlify authorization header is too long");
            esp_http_client_cleanup(http_client);
            return NULL;
        }
        result = esp_http_client_set_header(
            http_client, "Authorization", authorization);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Could not configure Netlify HTTP headers: %s",
                 esp_err_to_name(result));
        esp_http_client_cleanup(http_client);
        return NULL;
    }

    return http_client;
}

static void netlify_publish_task(void *arg)
{
    (void)arg;
    telemetry_t snapshot;
    int64_t last_publish_ms = 0;
    esp_http_client_handle_t http_client = NULL;

    for (;;) {
        if (xQueueReceive(
                netlify_telemetry_queue, &snapshot, portMAX_DELAY) != pdPASS) {
            continue;
        }

        const int64_t now_ms = esp_timer_get_time() / 1000;
        const int64_t elapsed_ms = now_ms - last_publish_ms;
        if (last_publish_ms > 0 && elapsed_ms < TELEMETRY_INTERVAL_MS) {
            const uint32_t delay_ms =
                (uint32_t)(TELEMETRY_INTERVAL_MS - elapsed_ms);
            vTaskDelay(pdMS_TO_TICKS(delay_ms + portTICK_PERIOD_MS - 1));
        }

        telemetry_t newest_snapshot;
        if (xQueueReceive(
                netlify_telemetry_queue, &newest_snapshot, 0) == pdPASS) {
            snapshot = newest_snapshot;
        }

        char payload[384];
        const int payload_len =
            format_status_json(&snapshot, payload, sizeof(payload));
        if (payload_len < 0 || (size_t)payload_len >= sizeof(payload)) {
            ESP_LOGE(TAG, "Could not format Netlify telemetry payload");
            continue;
        }

        if (http_client == NULL) {
            http_client = create_netlify_http_client();
            if (http_client == NULL) {
                vTaskDelay(pdMS_TO_TICKS(TELEMETRY_INTERVAL_MS));
                continue;
            }
        }

        esp_err_t result = esp_http_client_set_post_field(
            http_client, payload, payload_len);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "Could not set Netlify telemetry payload: %s",
                     esp_err_to_name(result));
            esp_http_client_cleanup(http_client);
            http_client = NULL;
            continue;
        }

        last_publish_ms = esp_timer_get_time() / 1000;
        result = esp_http_client_perform(http_client);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "Netlify telemetry POST failed: %s",
                     esp_err_to_name(result));
            esp_http_client_cleanup(http_client);
            http_client = NULL;
            continue;
        }

        const int status = esp_http_client_get_status_code(http_client);
        if (status < 200 || status >= 300) {
            ESP_LOGW(TAG, "Netlify telemetry POST returned HTTP %d", status);
        }
    }
}

static uint32_t test_triangle_wave(uint32_t phase)
{
    phase %= 120;
    return phase <= 60 ? phase : 120 - phase;
}

static void test_telemetry_task(void *arg)
{
    (void)arg;
    uint32_t sample = 0;

    ESP_LOGW(TAG,
             "TEST MODE: generating synthetic telemetry; STM32 UART is disabled");

    for (;;) {
        uint32_t values[6];
        const uint32_t phase = sample % 120;

        for (size_t i = 0; i < 4; ++i) {
            const uint32_t sensor_phase =
                (phase + (uint32_t)i * 30) % 120;
            values[i] = 900 + test_triangle_wave(sensor_phase) * 45;
        }
        values[4] = 300 + test_triangle_wave(phase) * 7;
        values[5] =
            250 + test_triangle_wave((phase + 30) % 120) * 8;

        update_telemetry(values);
        publish_sensor_values();
        ++sample;
        vTaskDelay(pdMS_TO_TICKS(TELEMETRY_INTERVAL_MS));
    }
}

static void uart_rx_task(void *arg)
{
    (void)arg;

    uint8_t bytes[64];
    char line[UART_LINE_MAX];
    size_t line_len = 0;
    bool dropping_line = false;

    for (;;) {
        const int count = uart_read_bytes(
            STM32_UART_PORT, bytes, sizeof(bytes), pdMS_TO_TICKS(100));
        if (count < 0) {
            ESP_LOGE(TAG, "UART read failed");
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        for (int i = 0; i < count; ++i) {
            const char byte = (char)bytes[i];

            if (byte == '\n') {
                if (!dropping_line && line_len > 0) {
                    uint32_t values[6];
                    line[line_len] = '\0';
                    if (parse_sensor_line(line, values)) {
                        update_telemetry(values);
                        publish_sensor_values();
                    } else {
                        ESP_LOGW(TAG, "Ignoring malformed STM32 UART line");
                    }
                }
                line_len = 0;
                dropping_line = false;
            } else if (!dropping_line) {
                if (line_len < sizeof(line) - 1) {
                    line[line_len++] = byte;
                } else {
                    ESP_LOGW(TAG, "Ignoring overlong STM32 UART line");
                    line_len = 0;
                    dropping_line = true;
                }
            }
        }
    }
}

static void start_stm32_uart(void)
{
    const uart_config_t uart_config = {
        .baud_rate = STM32_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(STM32_UART_PORT, 2048, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(STM32_UART_PORT, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(
        STM32_UART_PORT,
        ESP_UART_TX_GPIO,
        ESP_UART_RX_GPIO,
        UART_PIN_NO_CHANGE,
        UART_PIN_NO_CHANGE));
}

void app_main(void)
{
    if (CONFIG_SOLAR_NETLIFY_URL[0] == '\0') {
        ESP_LOGE(TAG, "Set the Netlify telemetry endpoint in menuconfig");
        abort();
    }
    if (CONFIG_SOLAR_NETLIFY_SECRET[0] == '\0') {
        ESP_LOGE(TAG, "Set the Netlify telemetry secret in menuconfig");
        abort();
    }

    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_result);

    connect_wifi();
    start_mqtt();

    netlify_telemetry_queue = xQueueCreate(1, sizeof(telemetry_t));
    if (netlify_telemetry_queue == NULL) {
        ESP_LOGE(TAG, "Could not create Netlify telemetry queue");
        abort();
    }

    BaseType_t netlify_task_result = xTaskCreate(
        netlify_publish_task, "netlify_publish", 6144, NULL, 5, NULL);
    if (netlify_task_result != pdPASS) {
        ESP_LOGE(TAG, "Could not create Netlify publishing task");
        abort();
    }

    BaseType_t task_result;
    if (SOLAR_TEST_MODE_ENABLED) {
        task_result = xTaskCreate(
            test_telemetry_task, "telemetry_test", 4096, NULL, 5, NULL);
    } else {
        start_stm32_uart();
        task_result = xTaskCreate(
            uart_rx_task, "stm32_uart_rx", 4096, NULL, 5, NULL);
    }
    if (task_result != pdPASS) {
        ESP_LOGE(TAG, "Could not create telemetry task");
        abort();
    }
}
