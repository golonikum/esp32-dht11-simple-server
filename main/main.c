#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "dht.h"

#include "secrets.h"

#define DHT_GPIO GPIO_NUM_16

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

static const char *TAG = "DHT_WEB";
static EventGroupHandle_t wifi_event_group;
static int retry_count = 0;

static float temperature = 0.0f;
static float humidity = 0.0f;
static bool sensor_valid = false;

static void read_dht_task(void *arg)
{
    while (1) {
        int16_t temp = 0;
        int16_t hum = 0;

        esp_err_t result = dht_read_data(
            DHT_TYPE_DHT11,
            DHT_GPIO,
            &hum,
            &temp
        );

        if (result == ESP_OK) {
            temperature = temp / 10.0f;
            humidity = hum / 10.0f;
            sensor_valid = true;

            ESP_LOGI(
                TAG,
                "Temperature: %.1f C, Humidity: %.1f%%",
                temperature,
                humidity
            );
        } else {
            sensor_valid = false;
            ESP_LOGW(TAG, "DHT11 read failed: %s", esp_err_to_name(result));
        }

        // DHT11 нельзя опрашивать слишком часто
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

static esp_err_t index_handler(httpd_req_t *request)
{
    char html[1200];

    if (sensor_valid) {
        snprintf(
            html,
            sizeof(html),
            "<!doctype html>"
            "<html lang=\"ru\">"
            "<head>"
            "<meta charset=\"utf-8\">"
            "<meta http-equiv=\"refresh\" content=\"30\">"
            "<title>ESP32 DHT11</title>"
            "<style>"
            "body{font-family:Arial;max-width:500px;margin:40px auto;"
            "padding:20px;background:#f2f2f2}"
            ".card{background:white;padding:25px;border-radius:12px;"
            "box-shadow:0 2px 8px #aaa}"
            "h1{color:#333}"
            ".value{font-size:28px;margin:15px 0}"
            "</style>"
            "</head>"
            "<body>"
            "<div class=\"card\">"
            "<h1>ESP32 + DHT11</h1>"
            "<div class=\"value\">Температура: %.1f &deg;C</div>"
            "<div class=\"value\">Влажность: %.1f %%</div>"
            "<p>Нажмите F5 для обновления.</p>"
            "</div>"
            "</body>"
            "</html>",
            temperature,
            humidity
        );
    } else {
        snprintf(
            html,
            sizeof(html),
            "<!doctype html>"
            "<html lang=\"ru\">"
            "<head><meta charset=\"utf-8\"><title>ESP32 DHT11</title></head>"
            "<body>"
            "<h1>ESP32 + DHT11</h1>"
            "<p>Не удалось прочитать данные датчика.</p>"
            "<p>Проверьте подключение и обновите страницу через F5.</p>"
            "</body>"
            "</html>"
        );
    }

    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_send(request, html, HTTPD_RESP_USE_STRLEN);

    return ESP_OK;
}

static httpd_handle_t start_webserver(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;

    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_uri_t index_uri = {
            .uri = "/",
            .method = HTTP_GET,
            .handler = index_handler,
            .user_ctx = NULL
        };

        httpd_register_uri_handler(server, &index_uri);
        ESP_LOGI(TAG, "HTTP server started");

        return server;
    }

    ESP_LOGE(TAG, "Failed to start HTTP server");
    return NULL;
}

static void wifi_event_handler(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data
)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (
        event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_STA_DISCONNECTED
    ) {
        if (retry_count < 10) {
            esp_wifi_connect();
            retry_count++;
            ESP_LOGW(TAG, "Retrying Wi-Fi connection...");
        } else {
            xEventGroupSetBits(wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (
        event_base == IP_EVENT &&
        event_id == IP_EVENT_STA_GOT_IP
    ) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;

        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));

        retry_count = 0;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void)
{
    wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(
        esp_event_handler_register(
            WIFI_EVENT,
            ESP_EVENT_ANY_ID,
            &wifi_event_handler,
            NULL
        )
    );

    ESP_ERROR_CHECK(
        esp_event_handler_register(
            IP_EVENT,
            IP_EVENT_STA_GOT_IP,
            &wifi_event_handler,
            NULL
        )
    );

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASSWORD,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to Wi-Fi: %s", WIFI_SSID);

    EventBits_t bits = xEventGroupWaitBits(
        wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE,
        pdFALSE,
        portMAX_DELAY
    );

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "Wi-Fi connected");
    } else {
        ESP_LOGE(TAG, "Wi-Fi connection failed");
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();

    if (
        ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND
    ) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }

    ESP_ERROR_CHECK(ret);

    xTaskCreate(
        read_dht_task,
        "read_dht_task",
        4096,
        NULL,
        5,
        NULL
    );

    wifi_init_sta();

    EventBits_t bits = xEventGroupGetBits(wifi_event_group);

    if (bits & WIFI_CONNECTED_BIT) {
        start_webserver();
    }
}