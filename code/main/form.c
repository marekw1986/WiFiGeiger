#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "form.h"

static const char* find_value(const char* form, const char* key)
{
	size_t key_len = strlen(key);

	while (form && *form) {
		if (strncmp(form, key, key_len) == 0 && form[key_len] == '=') return form + key_len + 1;
		form = strchr(form, '&');
		if (form) form++;
	}
	return NULL;
}

esp_err_t form_get_value(const char* form, const char* key, char* out, size_t out_size)
{
	size_t len = 0;
	const char *p = find_value(form, key);

	if (p == NULL) return ESP_ERR_NOT_FOUND;

	for (; *p && *p != '&'; p++) {
		char c = *p;
		if (c == '+') {
			c = ' ';
		}
		else if (c == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
			char hex[3] = {p[1], p[2], '\0'};
			c = strtol(hex, NULL, 16);
			p += 2;
		}
		if (len + 1 >= out_size) return ESP_ERR_INVALID_SIZE;
		out[len++] = c;
	}
	out[len] = '\0';
	return ESP_OK;
}
