#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_system.h"
#include "esp_log.h"
#include "cJSON.h"

#include "common.h"
#include "config.h"
#include "geiger.h"
#include "bme280.h"
#include "hamqtt.h"

#define VALUE_INTERVAL_MS       60000   /* all measurements are sent once a minute */
#define JSON_INTERVAL_MS        30000   /* JSON with all data, sent to the configured topic */
#define EXPIRE_AFTER_S          200     /* HA marks a sensor unavailable after three missing values */
#define WARMUP_S                59      /* time needed to gather radiation samples */
#define DISCOVERY_DELAY_MS      5000    /* HA needs time to subscribe before values are sent */
#define ACK_TIMEOUT_MS          35000   /* MQTT client repeats a message for 30 s */

#define HA_STATUS_TOPIC         "homeassistant/status"
#define HA_FIRMWARE_VERSION     __DATE__    /* there is no version number, so build date is reported */

/* Order has to match the table below */
enum {SENSOR_RADIATION, SENSOR_CPM, SENSOR_TEMPERATURE, SENSOR_HUMIDITY, SENSOR_PRESSURE, SENSOR_COUNT};
#define ALL_SENSORS ((1 << SENSOR_COUNT) - 1)

typedef struct {
	const char* name;
	const char* state_topic;
	const char* unit_of_measurement;
	const char* device_class;           /* NULL if HA has no proper class */
	const char* unique_id;
	uint8_t precision;                  /* decimal places shown by HA */
} ha_sensor_t;

static const ha_sensor_t sensors[SENSOR_COUNT] = {
	{"Promieniowanie",          "radiation",   "\xCE\xBC" "Sv/h", NULL,                   "rad",   3},
	{"Impulsy na minute",       "cpm",         "CPM",             NULL,                   "cpm",   0},
	{"Temperatura",             "temperature", "\xC2\xB0" "C",    "temperature",          "temp",  1},
	{"Wilgotnosc powietrza",    "humidity",    "%",               "humidity",             "hum",   1},
	{"Cisnienie atmosferyczne", "pressure",    "hPa",             "atmospheric_pressure", "press", 1}
};

static const char *TAG = "HA MQTT";

static char json_topic[64];
static char device_id[12];
static char base_topic[80];             /* configured topic and device ID */
static char status_topic[88];

/* Written by MQTT event handler */
static volatile uint8_t connected = 0;
static volatile uint8_t announce = 0;       /* new connection */
static volatile uint8_t ha_started = 0;     /* HA has announced its start */
static volatile uint32_t ha_started_timer = 0;
static volatile uint32_t ha_started_delay = 0;
static volatile int acked_id = 0;

/* Messages waiting to be sent, one bit for each sensor. A bit is cleared when
 * the broker acknowledges the message. */
static uint8_t pending_discovery = 0;
static uint8_t pending_values = 0;
static uint8_t pending_online = 0;
static uint8_t pending_json = 0;
static enum {SENDING_NOTHING, SENDING_DISCOVERY, SENDING_ONLINE, SENDING_VALUE, SENDING_JSON} sending = SENDING_NOTHING;
static uint8_t sending_mask = 0;
static int sending_id = 0;
static uint32_t sending_timer = 0;

static uint32_t values_timer = 0;           /* values are sent when values_delay passes since this time */
static uint32_t values_delay = 0;
static uint32_t json_timer = 0;


void hamqtt_init(const char* topic) {
	uint8_t mac[6];

	esp_read_mac(mac, ESP_MAC_WIFI_STA);
	snprintf(device_id, sizeof(device_id), "wg%02X%02X%02X", mac[3], mac[4], mac[5]);
	snprintf(json_topic, sizeof(json_topic), "%s", topic);
	snprintf(base_topic, sizeof(base_topic), "%s%s%s", json_topic, json_topic[0] ? "/" : "", device_id);
	snprintf(status_topic, sizeof(status_topic), "%s/status", base_topic);
}

const char* hamqtt_get_status_topic(void) {
	return status_topic;
}


void hamqtt_connected(esp_mqtt_client_handle_t client) {
	/* Not essential, without it only HA restarts will not be noticed */
	if (esp_mqtt_client_subscribe(client, HA_STATUS_TOPIC, 1) < 0) {
		ESP_LOGE(TAG, "Can't subscribe to %s", HA_STATUS_TOPIC);
	}
	announce = 1;
	connected = 1;
}

void hamqtt_disconnected(void) {
	connected = 0;
}

void hamqtt_published(int msg_id) {
	acked_id = msg_id;
}

/* The only subscribed topic is HA status, which is "online" when HA starts.
 * Discovery is then repeated after a random delay, so HA is not flooded by all
 * its devices at once. */
void hamqtt_received(const char* topic, int topic_len, const char* data, int data_len) {
	if (topic == NULL || data == NULL) return;
	if (topic_len != strlen(HA_STATUS_TOPIC) || memcmp(topic, HA_STATUS_TOPIC, topic_len)) return;
	if (data_len != 6 || memcmp(data, "online", 6)) return;

	ESP_LOGI(TAG, "Home Assistant is online");
	ha_started_timer = millis();
	ha_started_delay = 1000 + esp_random() % 4000;
	ha_started = 1;
}


/* Discovery, availability and all values are sent again, so HA gets a complete
 * set even if it or the broker has lost previous messages. */
static void start_announcement(void) {
	ha_started = 0;
	pending_discovery = ALL_SENSORS;
	pending_online = 1;
	pending_values = 0;
}

/* "~" is replaced with the base topic by HA. Result has to be freed. */
static char* prepare_discovery(uint8_t sensor, char* topic, size_t topic_size) {
	const ha_sensor_t* s = &sensors[sensor];
	cJSON *root, *dev, *ids, *origin;
	char buf[32];
	char *out;
	config_t *config;

	config = malloc(sizeof(config_t));      //it is quite big for the stack
	if (config == NULL) return NULL;
	if (config_get_current(config) == ESP_FAIL) {
		free(config);
		return NULL;
	}
	root = cJSON_CreateObject();
	if (root == NULL) {
		free(config);
		return NULL;
	}

	snprintf(topic, topic_size, "homeassistant/sensor/%s%s/config", device_id, s->unique_id);

	cJSON_AddStringToObject(root, "~", base_topic);
	cJSON_AddStringToObject(root, "name", s->name);
	snprintf(buf, sizeof(buf), "%s%s", device_id, s->unique_id);
	cJSON_AddStringToObject(root, "uniq_id", buf);
	snprintf(buf, sizeof(buf), "~/%s", s->state_topic);
	cJSON_AddStringToObject(root, "stat_t", buf);
	cJSON_AddStringToObject(root, "avty_t", "~/status");
	cJSON_AddStringToObject(root, "unit_of_meas", s->unit_of_measurement);
	if (s->device_class != NULL) cJSON_AddStringToObject(root, "dev_cla", s->device_class);
	cJSON_AddStringToObject(root, "stat_cla", "measurement");
	cJSON_AddNumberToObject(root, "sug_dsp_prc", s->precision);
	cJSON_AddNumberToObject(root, "exp_aft", EXPIRE_AFTER_S);

	cJSON_AddItemToObject(root, "dev", dev = cJSON_CreateObject());
	cJSON_AddItemToObject(dev, "ids", ids = cJSON_CreateArray());
	cJSON_AddItemToArray(ids, cJSON_CreateString(device_id));
	cJSON_AddStringToObject(dev, "name", config->devname[0] ? config->devname : "WiFiGeiger");
	cJSON_AddStringToObject(dev, "mf", "DIY");
	cJSON_AddStringToObject(dev, "mdl", "WiFiGeiger");
	cJSON_AddStringToObject(dev, "sw", HA_FIRMWARE_VERSION);

	cJSON_AddItemToObject(root, "o", origin = cJSON_CreateObject());
	cJSON_AddStringToObject(origin, "name", "WiFiGeiger");
	cJSON_AddStringToObject(origin, "sw", HA_FIRMWARE_VERSION);

	out = cJSON_PrintUnformatted(root);
	cJSON_Delete(root);
	free(config);
	return out;
}

/* Returns 0 when there is no valid value */
static uint8_t prepare_value(uint8_t sensor, char* buf, size_t size) {
	bme_data_t bme;

	switch (sensor) {
		case SENSOR_RADIATION:
			snprintf(buf, size, "%.4f", cpm2sievert(geiger_get_cpm()));
			return 1;
		case SENSOR_CPM:
			snprintf(buf, size, "%u", (unsigned)geiger_get_cpm());
			return 1;
	}

	if (!bme_get_data(&bme)) return 0;
	switch (sensor) {
		case SENSOR_TEMPERATURE:
			snprintf(buf, size, "%.2f", bme.temperature);
			return 1;
		case SENSOR_HUMIDITY:
			snprintf(buf, size, "%.2f", bme.humidity);
			return 1;
		case SENSOR_PRESSURE:
			snprintf(buf, size, "%.2f", bme.pressure);
			return 1;
	}
	return 0;
}

static uint8_t lowest_bit(uint8_t mask) {
	uint8_t i = 0;
	while (!(mask & (1 << i))) i++;
	return i;
}

/* Called when the broker has acknowledged current message */
static void message_acknowledged(void) {
	switch (sending) {
		case SENDING_DISCOVERY:
			pending_discovery &= ~sending_mask;
			break;
		case SENDING_ONLINE:
			pending_online = 0;
			values_timer = millis();
			values_delay = DISCOVERY_DELAY_MS;
			break;
		case SENDING_VALUE:
			pending_values &= ~sending_mask;
			break;
		case SENDING_JSON:
			pending_json = 0;
			break;
		default:
			break;
	}
	sending = SENDING_NOTHING;
}

static void publish(esp_mqtt_client_handle_t client, uint8_t type, const char* topic, const char* data) {
	/* Values are not retained, otherwise HA could take an old value for a new one */
	int retain = (type == SENDING_DISCOVERY) || (type == SENDING_ONLINE);
	int id = esp_mqtt_client_publish(client, topic, data, 0, 1, retain);

	if (id <= 0) {
		ESP_LOGE(TAG, "Can't publish to %s", topic);
		return;     //it is still pending, so it will be repeated
	}
	ESP_LOGI(TAG, "Sent to %s, msg_id=%d", topic, id);
	sending = type;
	sending_id = id;
	sending_timer = millis();
}

/* Sends at most one message, the next one has to wait for acknowledgement */
void hamqtt_handle(esp_mqtt_client_handle_t client) {
	char topic[128];
	char value[16];
	char *data;
	uint8_t sensor;

	if (!connected) {
		sending = SENDING_NOTHING;
		return;
	}
	if (announce) {
		announce = 0;
		sending = SENDING_NOTHING;
		acked_id = 0;
		start_announcement();
	}

	if (sending != SENDING_NOTHING) {
		if (acked_id == sending_id) message_acknowledged();
		else if ((uint32_t)(millis()-sending_timer) > ACK_TIMEOUT_MS) {
			ESP_LOGE(TAG, "No acknowledgement, msg_id=%d", sending_id);
			sending = SENDING_NOTHING;
		}
		else return;
	}

	if (ha_started && ((uint32_t)(millis()-ha_started_timer) > ha_started_delay)) {
		start_announcement();
	}
	if (get_uptime() > WARMUP_S) {
		if (!pending_discovery && !pending_online && ((uint32_t)(millis()-values_timer) >= values_delay)) {
			values_timer = millis();
			values_delay = VALUE_INTERVAL_MS;
			pending_values = ALL_SENSORS;
		}
		if (json_topic[0] && (json_timer == 0 || (uint32_t)(millis()-json_timer) >= JSON_INTERVAL_MS)) {
			json_timer = millis();
			pending_json = 1;
		}
	}

	if (pending_discovery) {
		sensor = lowest_bit(pending_discovery);
		data = prepare_discovery(sensor, topic, sizeof(topic));
		if (data == NULL) return;
		sending_mask = 1 << sensor;
		publish(client, SENDING_DISCOVERY, topic, data);
		free(data);
		return;
	}
	if (pending_online) {
		publish(client, SENDING_ONLINE, status_topic, "online");
		return;
	}
	while (pending_values) {
		sensor = lowest_bit(pending_values);
		if (!prepare_value(sensor, value, sizeof(value))) {
			/* Nothing is better than a false value, HA will mark this sensor as unavailable */
			pending_values &= ~(1 << sensor);
			continue;
		}
		snprintf(topic, sizeof(topic), "%s/%s", base_topic, sensors[sensor].state_topic);
		sending_mask = 1 << sensor;
		publish(client, SENDING_VALUE, topic, value);
		return;
	}
	if (pending_json) {
		data = constructDataJSON();
		if (data == NULL) return;
		publish(client, SENDING_JSON, json_topic, data);
		free(data);
	}
}
