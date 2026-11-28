#ifndef GOLD_JSON_H
#define GOLD_JSON_H

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

struct device;

extern cJSON *parse_json_object(const char *text);
extern cJSON *read_json_fd(int descriptor);
extern double json_number(const cJSON *record, const char *key);
extern const char *json_string(const cJSON *record, const char *key);
extern int read_record(const struct device *device,
                       const char *name,
                       cJSON **record);
extern int json_read_string(const cJSON *record,
                            const char *key,
                            size_t capacity,
                            char *value);
extern int json_read_bool(const cJSON *record, const char *key, bool *value);

#endif
