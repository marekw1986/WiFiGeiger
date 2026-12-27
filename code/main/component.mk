#
# "main" pseudo-component makefile.
#
# (Uses default behaviour of compiling all source files in directory, adding 'include' to include path.)

# web_pages.c is generated in the build directory from the files in code/html.
# The directories are listed too, so that removing a file is noticed.
HTML_DIR := $(PROJECT_PATH)/html

COMPONENT_OBJS := $(notdir $(patsubst %.c,%.o,$(wildcard $(COMPONENT_PATH)/*.c))) web_pages.o
COMPONENT_EXTRA_CLEAN := web_pages.c

web_pages.c: $(PROJECT_PATH)/webpages.py $(shell find $(HTML_DIR))
	$(PYTHON) $< $(HTML_DIR) $@

web_pages.o: web_pages.c $(COMPONENT_PATH)/web_pages.h
	$(CC) $(CFLAGS) $(CPPFLAGS) -I $(COMPONENT_PATH) -c $< -o $@
