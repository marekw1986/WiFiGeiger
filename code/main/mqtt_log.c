#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "esp_wifi.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_netif.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

#include "lwip/sockets.h"
#include "lwip/dns.h"
#include "lwip/netdb.h"

#include "esp_log.h"

#include "cJSON.h"

#include "common.h"
#include "config.h"
#include "mqtt_client.h"
#include "mqtt_log.h"
#include "hamqtt.h"
#include "geiger.h"
#include "ds3231.h"


static const char *TAG = "MQTT log";
static char mqtt_uri[512];

esp_mqtt_client_config_t mqtt_cfg = {
	//.uri = "mqtt://192.168.1.105:1883",
};

esp_mqtt_client_handle_t client = NULL;
static uint8_t mqtt_connected = 0;
static time_t mqtt_last_log_time = 0;

static void connect_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);
static void disconnect_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);


static esp_err_t mqtt_event_handler_cb(esp_mqtt_event_handle_t event)
{
    esp_mqtt_client_handle_t client = event->client;
    // your_context_t *context = event->context;
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
            mqtt_connected = 1;
            hamqtt_connected(client);
            break;
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
            mqtt_connected = 0;
            hamqtt_disconnected();
            break;

        case MQTT_EVENT_SUBSCRIBED:
            ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d", event->msg_id);
            //msg_id = esp_mqtt_client_publish(client, "/topic/qos0", "data", 0, 0, 0);
           // ESP_LOGI(TAG, "sent publish successful, msg_id=%d", msg_id);
            break;
        case MQTT_EVENT_UNSUBSCRIBED:
            ESP_LOGI(TAG, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
            mqtt_last_log_time = get_uptime();
            hamqtt_published(event->msg_id);
            break;
        case MQTT_EVENT_DATA:
            ESP_LOGI(TAG, "MQTT_EVENT_DATA");
            printf("TOPIC=%.*s\r\n", event->topic_len, event->topic);
            printf("DATA=%.*s\r\n", event->data_len, event->data);
            if (event->data_len == event->total_data_len) {
                hamqtt_received(event->topic, event->topic_len, event->data, event->data_len);
            }
            break;
        case MQTT_EVENT_ERROR:
            ESP_LOGI(TAG, "MQTT_EVENT_ERROR");
            break;
        default:
            ESP_LOGI(TAG, "Other event id:%d", event->event_id);
            break;
    }
    return ESP_OK;
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    ESP_LOGD(TAG, "Event dispatched from event loop base=%s, event_id=%d", base, event_id);
    mqtt_event_handler_cb(event_data);
}


void mqtt_client_init(void) {
	ESP_LOGI(TAG, "Itializing MQTT client");
	config_t config;
	if (config_get_current(&config) == ESP_FAIL) {
		ESP_LOGE(TAG, "Cant read configuration data");
		return;
	}
	if (strlen(config.mqtt_server) == 0) {
		ESP_LOGI(TAG, "MQTT server address empty - disabled");
		return;
	}
    //.uri = "mqtt://192.168.1.105:1883"
    if (strlen(config.mqtt_username) == 0) {
		snprintf(mqtt_uri, sizeof(mqtt_uri)-1, "mqtt://%s:%d", config.mqtt_server, config.mqtt_port);
	}
	else {
		snprintf(mqtt_uri, sizeof(mqtt_uri)-1, "mqtt://%s:%s@%s:%d", config.mqtt_username, config.mqtt_password, config.mqtt_server, config.mqtt_port);
	}
    mqtt_cfg.uri = mqtt_uri;
	//strncpy(mqtt_server, config.mqtt_server, sizeof(config.mqtt_server)-1);
	hamqtt_init(config.mqtt_topic);
	//Broker publishes this message when the connection is lost
	mqtt_cfg.lwt_topic = hamqtt_get_status_topic();
	mqtt_cfg.lwt_msg = "offline";
	mqtt_cfg.lwt_qos = 1;
	mqtt_cfg.lwt_retain = 1;
	mqtt_cfg.keepalive = 60;
	client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, client);
	ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &connect_handler, &client));
}

void mqtt_client_deinit(void) {
	ESP_LOGI(TAG, "Deinitializing MQTT client");
	mqtt_client_stop();
	esp_mqtt_client_destroy(client);
	client = NULL;
	mqtt_connected = 0;
}

void mqtt_client_stop(void) {
	ESP_ERROR_CHECK(esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &disconnect_handler));
	mqtt_connected = 0;	//client stopped on purpose does not report it
	hamqtt_disconnected();
	esp_mqtt_client_stop(client);
}

time_t mqtt_get_last_log_time(void) {
    return mqtt_last_log_time;
}

uint8_t mqtt_get_connection_status(void) {
    return mqtt_connected;
}

void mqtt_client_handle(void) {
	if (client != NULL) hamqtt_handle(client);
}

static void disconnect_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data)
{
	ESP_LOGI(TAG, "MQTT disconnect handler (STA lost connection with AP)");
	ESP_ERROR_CHECK(esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &disconnect_handler));
	mqtt_connected = 0;	//client stopped on purpose does not report it
	hamqtt_disconnected();
	esp_mqtt_client_stop(client);
}

static void connect_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data)
{
	ESP_LOGI(TAG, "MQTT connect handler (GOT IP)");
	config_t config;
	if (config_get_current(&config) == ESP_FAIL) return;
	if (strlen(config.mqtt_server) == 0) return;	//Ignore MQTT if server address was left empty
	ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &disconnect_handler, &client));
    if (strlen(config.mqtt_username) == 0) {
		snprintf(mqtt_uri, sizeof(mqtt_uri)-1, "mqtt://%s:%d", config.mqtt_server, config.mqtt_port);
	}
	else {
		snprintf(mqtt_uri, sizeof(mqtt_uri)-1, "mqtt://%s:%s@%s:%d", config.mqtt_username, config.mqtt_password, config.mqtt_server, config.mqtt_port);
	}
    esp_mqtt_client_set_uri(client, mqtt_uri);
	esp_mqtt_client_start(client);
}
