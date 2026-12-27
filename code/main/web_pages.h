#ifndef WEB_PAGES_H
#define WEB_PAGES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Files from code/html, packed by webpages.py during the build */
typedef struct {
	const char *uri;
	const char *type;
	const char *etag;
	const uint8_t *data;
	size_t size;
	bool gzipped;
} web_page_t;

extern const web_page_t web_pages[];
extern const size_t web_pages_count;

#endif
