#ifndef _HAMQTT_H_
#define _HAMQTT_H_

#include "mqtt_client.h"

/* Home Assistant handling: discovery, availability and measurements.
 * First group of functions is called from MQTT event handler and only takes
 * notes. Everything is sent by hamqtt_handle, which may block for a while. */

void hamqtt_init(const char* topic);
const char* hamqtt_get_status_topic(void);

void hamqtt_connected(esp_mqtt_client_handle_t client);
void hamqtt_disconnected(void);
void hamqtt_published(int msg_id);
void hamqtt_received(const char* topic, int topic_len, const char* data, int data_len);

void hamqtt_handle(esp_mqtt_client_handle_t client);

#endif //_HAMQTT_H_
