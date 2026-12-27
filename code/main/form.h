#ifndef _FORM_H_
#define _FORM_H_

#include <stddef.h>
#include "esp_err.h"

/* Finds a field of a form sent by the browser (key=value&key=value) and decodes
 * it: '+' is a space, %XX is any other special character.
 * ESP_ERR_NOT_FOUND if there is no such field, ESP_ERR_INVALID_SIZE if it does
 * not fit in out, together with the terminating zero. */
esp_err_t form_get_value(const char* form, const char* key, char* out, size_t out_size);

#endif //_FORM_H_
