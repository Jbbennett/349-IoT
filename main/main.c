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
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mqtt_client.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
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

static const char *TAG = "solar_tracker";
static EventGroupHandle_t wifi_event_group;
static int wifi_retry_count;
static esp_mqtt_client_handle_t mqtt_client;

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

static const char dashboard_html[] =
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Solar Tracker</title><style>"
    "body{font:16px system-ui,sans-serif;background:#101820;color:#eef4f7;"
    "margin:0;padding:24px}main{max-width:900px;margin:auto}h1{color:#ffd166}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));"
    "gap:12px}.card{background:#1d2b36;border-radius:12px;padding:18px}"
    ".value{font-size:2rem;font-weight:700}.muted{color:#aec0ca}"
    "#status{font-weight:700}.online{color:#70e1a1}.offline{color:#ff8585}"
    "</style></head><body><main><h1>Solar tracker</h1>"
    "<p id=\"status\" class=\"offline\">Waiting for STM32 telemetry</p>"
    "<div class=\"grid\">"
    "<section class=\"card\"><h2>Elevation command</h2><div class=\"value\" id=\"elevation\">--</div>"
    "<p class=\"muted\">Estimated degrees</p></section>"
    "<section class=\"card\"><h2>Azimuth command</h2><div class=\"value\" id=\"azimuth\">--</div>"
    "<p class=\"muted\">Estimated degrees</p></section>"
    "<section class=\"card\"><h2>PA2 / LDR 1</h2><div class=\"value\" id=\"ldr0\">--</div></section>"
    "<section class=\"card\"><h2>PA3 / LDR 2</h2><div class=\"value\" id=\"ldr1\">--</div></section>"
    "<section class=\"card\"><h2>PA4 / LDR 3</h2><div class=\"value\" id=\"ldr2\">--</div></section>"
    "<section class=\"card\"><h2>PA5 / LDR 4</h2><div class=\"value\" id=\"ldr3\">--</div></section>"
    "<section class=\"card\"><h2>Samples received</h2><div class=\"value\" id=\"samples\">0</div></section>"
    "<section class=\"card\"><h2>ESP32 uptime</h2><div class=\"value\" id=\"uptime\">0 s</div></section>"
    "</div><p class=\"muted\">Angles are estimates from the STM32 servo commands, "
    "not measured feedback. Refreshes once per second.</p></main><script>"
    "const el=id=>document.getElementById(id);"
    "async function refresh(){try{const r=await fetch('/api/status',{cache:'no-store'});"
    "if(!r.ok)throw Error('HTTP '+r.status);const d=await r.json();"
    "el('status').textContent=d.online?'Tracking data live':'Waiting for STM32 telemetry';"
    "el('status').className=d.online?'online':'offline';"
    "el('elevation').textContent=d.elevation_deg.toFixed(1)+'°';"
    "el('azimuth').textContent=d.azimuth_deg.toFixed(1)+'°';"
    "d.ldr.forEach((v,i)=>el('ldr'+i).textContent=v);"
    "el('samples').textContent=d.sample_count.toLocaleString();"
    "el('uptime').textContent=Math.floor(d.uptime_ms/1000)+' s';"
    "}catch(e){el('status').textContent='Dashboard update failed';"
    "el('status').className='offline';}}refresh();setInterval(refresh,1000);"
    "</script></body></html>";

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
        ",\"online\":%s}",
        snapshot->ldr[0], snapshot->ldr[1], snapshot->ldr[2],
        snapshot->ldr[3], (unsigned)snapshot->elevation_position,
        (unsigned)snapshot->azimuth_position,
        (unsigned)(elevation_tenths / 10),
        (unsigned)(elevation_tenths % 10),
        (unsigned)(azimuth_tenths / 10),
        (unsigned)(azimuth_tenths % 10),
        snapshot->sample_count, uptime_ms, online ? "true" : "false");
}

static esp_err_t dashboard_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_send(request, dashboard_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_handler(httpd_req_t *request)
{
    telemetry_t snapshot;
    char json[384];
    copy_latest_telemetry(&snapshot);

    const int json_length = format_status_json(&snapshot, json, sizeof(json));
    if (json_length < 0 || (size_t)json_length >= sizeof(json)) {
        ESP_LOGE(TAG, "Could not format dashboard status");
        return httpd_resp_send_err(
            request, HTTPD_500_INTERNAL_SERVER_ERROR, "Status formatting failed");
    }

    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, json, json_length);
}

static void start_web_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;

    ESP_ERROR_CHECK(httpd_start(&server, &config));
    const httpd_uri_t dashboard_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = dashboard_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t status_uri = {
        .uri = "/api/status",
        .method = HTTP_GET,
        .handler = status_handler,
        .user_ctx = NULL,
    };

    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &dashboard_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status_uri));
    ESP_LOGI(TAG, "Local dashboard HTTP server started");
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;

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
        const ip_event_got_ip_t *got_ip = event_data;
        wifi_retry_count = 0;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
        ESP_LOGI(TAG, "Wi-Fi connected; dashboard at http://" IPSTR "/",
                 IP2STR(&got_ip->ip_info.ip));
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
        static int64_t last_netlify_publish_ms;
        const int64_t now_ms = esp_timer_get_time() / 1000;
        if (now_ms - last_netlify_publish_ms >= 1000) {
            last_netlify_publish_ms = now_ms;

            esp_http_client_config_t http_config = {
                .url = CONFIG_SOLAR_NETLIFY_URL,
                .method = HTTP_METHOD_POST,
                .timeout_ms = 5000,
                .crt_bundle_attach = esp_crt_bundle_attach,
            };
            esp_http_client_handle_t http_client =
                esp_http_client_init(&http_config);
            if (http_client != NULL) {
                esp_http_client_set_header(
                    http_client, "Content-Type", "application/json");
                if (CONFIG_SOLAR_NETLIFY_SECRET[0] != '\0') {
                    char authorization[256];
                    snprintf(authorization, sizeof(authorization),
                             "Bearer %s", CONFIG_SOLAR_NETLIFY_SECRET);
                    esp_http_client_set_header(
                        http_client, "Authorization", authorization);
                }
                esp_http_client_set_post_field(
                    http_client, payload, payload_len);

                esp_err_t result = esp_http_client_perform(http_client);
                if (result != ESP_OK) {
                    ESP_LOGW(TAG, "Netlify telemetry POST failed: %s",
                             esp_err_to_name(result));
                } else {
                    const int status =
                        esp_http_client_get_status_code(http_client);
                    if (status < 200 || status >= 300) {
                        ESP_LOGW(TAG,
                                 "Netlify telemetry POST returned HTTP %d",
                                 status);
                    }
                }
                esp_http_client_cleanup(http_client);
            }
        }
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
    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_result);

    connect_wifi();
    start_web_server();
    start_mqtt();
    start_stm32_uart();

    BaseType_t task_result = xTaskCreate(
        uart_rx_task, "stm32_uart_rx", 4096, NULL, 5, NULL);
    if (task_result != pdPASS) {
        ESP_LOGE(TAG, "Could not create STM32 UART task");
        abort();
    }
}
