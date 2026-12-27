#include <esp_http_server.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "http_server.h"
#include "mqtt_log.h"
#include "cJSON.h"
#include "wifi.h"
#include "wificgi.h"
#include "form.h"

#define MAX_BODY_LEN	1024

static const char *TAG = "HTTPD-WiFiCGI";

uint16_t ap_count = 0;
wifi_ap_record_t *ap_info;

char new_ssid[33];
char new_password[65];

static int scanInProgress = 0;
os_timer_t scan_timer;
os_timer_t connect_timer;

static char* constructAPsJSON(void);
static char* constructWiFiConJSON(void);
static void scan_timer_func(void* param);
static void connect_timer_func(void* param);

esp_err_t wifiscan_cgi_get_handler(httpd_req_t *req)
{
	char *out;
	
	if (!check_authentication(req)) {return ESP_OK;}
     
    out = constructAPsJSON();
    if (out) {
		httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, out, strlen(out));
        free(out);
        wifi_mode_t mode;
        if (esp_wifi_get_mode(&mode) == ESP_OK) {
			if (( (mode == WIFI_MODE_STA) || (mode == WIFI_MODE_APSTA) ) && !scanInProgress) {
				os_timer_disarm(&scan_timer);
				os_timer_setfn(&scan_timer, scan_timer_func, NULL);
				os_timer_arm(&scan_timer, 500, 0);	
			}
		}
        return ESP_OK;        
    }
     
    return ESP_FAIL;
}


esp_err_t connstatus_cgi_get_handler(httpd_req_t *req)
{
	char *out;
	
	if (!check_authentication(req)) {return ESP_OK;}
     
    out = constructWiFiConJSON();
    if (out) {
		httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, out, strlen(out));
        free(out);
        return ESP_OK;        
    }
     
    return ESP_FAIL;
}

esp_err_t setmode_cgi_get_handler(httpd_req_t *req)
{
    char*  buf;
    size_t buf_len;
    
    if (!check_authentication(req)) {return ESP_OK;}

    /* Read URL query string length and allocate memory for length + 1,
     * extra byte for null termination */
    buf_len = httpd_req_get_url_query_len(req) + 1;
    if (buf_len > 1) {
        buf = malloc(buf_len);
        if (buf) {
            if (httpd_req_get_url_query_str(req, buf, buf_len) == ESP_OK) {
                ESP_LOGI(TAG, "Found URL query => %s", buf);
                char param[32];
                /* Get value of expected key from query string */
                if (httpd_query_key_value(buf, "mode", param, sizeof(param)) == ESP_OK) {
                    ESP_LOGI(TAG, "Found URL query parameter => mode=%s", param);
                    esp_wifi_set_mode(atoi(param));
                }
            }
            free(buf);
        }
    }
    /* Send response with custom headers and body set as the
     * string passed in user context*/
    const char* resp_str = "<html><head>\
    <script language=\"JavaScript\" type=\"text/javascript\">\
    function redirect() {location.href=\"/ui/wifi\";}\
	</script>\
    </head><body onload=\"redirect()\"></body></html>";
    httpd_resp_send(req, resp_str, strlen(resp_str));

    return ESP_OK;
}

/* Reads the POST body as a string to be freed by the caller, NULL on error */
static char* read_body(httpd_req_t *req)
{
	size_t received = 0;
	char *buf;

	if (req->content_len == 0 || req->content_len > MAX_BODY_LEN) return NULL;
	buf = malloc(req->content_len + 1);
	if (buf == NULL) return NULL;
	while (received < req->content_len) {
		int ret = httpd_req_recv(req, buf + received, req->content_len - received);
		if (ret <= 0) {
			free(buf);
			return NULL;
		}
		received += ret;
	}
	buf[received] = '\0';
	return buf;
}

esp_err_t connect_cgi_post_handler(httpd_req_t *req)
{
	char essid[sizeof(new_ssid)];
	char passwd[sizeof(new_password)];
	const char *error = NULL;

	if (!check_authentication(req)) {return ESP_OK;}

	char *buf = read_body(req);
	if (form_get_value(buf, "essid", essid, sizeof(essid)) != ESP_OK || essid[0] == '\0') {
		error = "Nie wybrano sieci WiFi.";
	}
	else if (form_get_value(buf, "passwd", passwd, sizeof(passwd)) != ESP_OK
	         || (passwd[0] != '\0' && strlen(passwd) < 8)) {
		error = "Haslo musi miec od 8 do 64 znakow (albo byc puste, jesli siec jest otwarta).";
	}
	free(buf);
	if (error) {
		httpd_resp_set_status(req, HTTPD_400);
		httpd_resp_set_type(req, "text/plain");
		return httpd_resp_send(req, error, strlen(error));
	}

	ESP_LOGI(TAG, "ESSID: %s", essid);
	strcpy(new_ssid, essid);
	strcpy(new_password, passwd);
	os_timer_disarm(&connect_timer);
	os_timer_setfn(&connect_timer, connect_timer_func, NULL);
	os_timer_arm(&connect_timer, 500, 0);

    httpd_resp_set_hdr(req, "Location", "/ui/wifi/connecting.html");
    httpd_resp_set_status(req, "301 Moved Permanently");
    httpd_resp_send(req, "", strlen(""));

    return ESP_OK;
}

esp_err_t wifiinfo_get_handler(httpd_req_t *req) {
	char *data;
    cJSON *root;
    
    if (!check_authentication(req)) {return ESP_OK;}
	
	root = cJSON_CreateObject();
	{
		char buff[32];
		wifi_mode_t mode;
		if (esp_wifi_get_mode(&mode) == ESP_OK) {
			switch(mode) {
				case WIFI_MODE_STA:
				snprintf(buff, sizeof(buff)-1, "STA");
				break;
				case WIFI_MODE_AP:
				snprintf(buff, sizeof(buff)-1, "AP");
				break;
				case WIFI_MODE_APSTA:
				snprintf(buff, sizeof(buff)-1, "AP+STA");
				break;
				default:
				snprintf(buff, sizeof(buff)-1, "undetermined (error)");
				break;	
			}
			cJSON_AddStringToObject(root, "mode", buff);
		}
		wifi_config_t wifi_cfg;
		if (esp_wifi_get_config(ESP_IF_WIFI_STA, &wifi_cfg) == ESP_OK) {
			cJSON_AddStringToObject(root, "ssid", (const char*)wifi_cfg.sta.ssid);
		}
	}
	data = cJSON_Print(root);
	cJSON_Delete(root);
	httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, data, strlen(data));
    free(data);	
	
	return ESP_OK;
}

void scan_end_event(void* handler_arg, esp_event_base_t base, int32_t id, void* event_data)
{   
    ESP_LOGI(TAG, "Scan ended");
    scanInProgress = 0;
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&ap_count));
    ESP_LOGI(TAG, "Total APs scanned = %u", ap_count);
    if (ap_count > 0) {
		ap_info = (wifi_ap_record_t*)malloc(ap_count * sizeof(wifi_ap_record_t));
		if (ap_info) {
			ESP_ERROR_CHECK(esp_wifi_scan_get_ap_records(&ap_count, ap_info));
			for (int i = 0; i < ap_count; i++) {
				ESP_LOGI(TAG, "SSID \t\t%s", ap_info[i].ssid);
				ESP_LOGI(TAG, "RSSI \t\t%d", ap_info[i].rssi);
				ESP_LOGI(TAG, "Channel \t\t%d\n", ap_info[i].primary);
			}
		}
		else {
			ap_count = 0;
		}
	}
}

static char* constructAPsJSON(void) {
	cJSON *root;
	cJSON *result;
    cJSON *APs;
    cJSON *ap_object;
    
    char buf[32];
	char *out;
	
	root = cJSON_CreateObject();
    if (root == NULL) return NULL;
	cJSON_AddItemToObject(root, "result", result = cJSON_CreateObject());
	cJSON_AddNumberToObject(result, "inProgress", scanInProgress);
    if ( scanInProgress == 0 ) {
        APs = cJSON_AddArrayToObject(result, "APs");
        for (int i = 0; i < ap_count; i++) {
			cJSON_AddItemToArray(APs, ap_object = cJSON_CreateObject());
			cJSON_AddStringToObject(ap_object, "essid", (const char*)ap_info[i].ssid);
			snprintf(buf, sizeof(buf)-1, "%02hhx:%02hhx:%02hhx:%02hhx:%02hhx:%02hhx", ap_info[i].bssid[0],  ap_info[i].bssid[1], ap_info[i].bssid[2], ap_info[i].bssid[3], ap_info[i].bssid[4], ap_info[i].bssid[5]);
			cJSON_AddStringToObject(ap_object, "bssid", buf);
			cJSON_AddNumberToObject(ap_object, "rssi", ap_info[i].rssi);
			cJSON_AddNumberToObject(ap_object, "enc", ap_info[i].authmode);
			cJSON_AddNumberToObject(ap_object, "channel", ap_info[i].primary);
		}
    }
	out = cJSON_Print(root);
	cJSON_Delete(root);
    if (out == NULL) return NULL;
	
	return out;
}


static char* constructWiFiConJSON(void) {
	cJSON *root;
    
    char buf[32];
	char *out;
	
	root = cJSON_CreateObject();
    if (root == NULL) return NULL;
    switch(conTryStatus) {
        case CONNTRY_IDLE:
        cJSON_AddStringToObject(root, "status", "idle");
        break;
        
        case CONNTRY_WORKING:
        cJSON_AddStringToObject(root, "status", "working");
        break;
        
        case CONNTRY_SUCCESS:
        cJSON_AddStringToObject(root, "status", "success");
        //also print IP
        tcpip_adapter_ip_info_t ip_info;
        tcpip_adapter_get_ip_info(TCPIP_ADAPTER_IF_STA, &ip_info);
        snprintf(buf, sizeof(buf)-1, IPSTR, IP2STR(&ip_info.ip));
        cJSON_AddStringToObject(root, "ip", buf);
        break;
        
        default:
        cJSON_AddStringToObject(root, "status", "fail");
        break;
    }
	out = cJSON_Print(root);
	cJSON_Delete(root);
    if (out == NULL) return NULL;
	
	return out;
}

static void scan_timer_func(void* param) {
	wifi_scan_config_t scan_config = {
		.ssid = 0,
		.bssid = 0,
		.channel = 0,	/* 0--all channel scan */
		.show_hidden = 0,
		.scan_type = WIFI_SCAN_TYPE_ACTIVE,
		.scan_time.active.min = 120,
		.scan_time.active.max = 150,
	};	
	
	ESP_LOGI(TAG, "Scanning WiFi"); 
	if (ap_info) {
		free(ap_info);
		ap_info = NULL;
	}
	ap_count = 0;
	/* Set before the start, as the scan may end before this function does */
	scanInProgress = 1;
	esp_err_t err = esp_wifi_scan_start(&scan_config, false);
	if (err != ESP_OK) {
		/* The page asks again in a second, which starts the next scan */
		scanInProgress = 0;
		ESP_LOGW(TAG, "Can't start scanning (0x%x)", err);
	}
}

static void connect_timer_func(void* param) {
	ESP_LOGI(TAG, "Connecting to AP %s, password is %s", new_ssid, new_password);
	wifi_connect_to_ap(new_ssid, new_password);
	//wifi_connect_sta(new_ssid, new_password);
	//esp_restart();
}
