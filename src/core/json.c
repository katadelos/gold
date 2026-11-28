#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/json.h"

#define MAX_JSON_SIZE (256 * 1024)

cJSON *parse_json_object(const char *text) {
    cJSON *record = cJSON_ParseWithOpts(text, NULL, true);

    if (!cJSON_IsObject(record)) {
        cJSON_Delete(record);
        errno = EINVAL;
        return NULL;
    }
    return record;
}

int read_record(const struct device *device, const char *name, cJSON **record) {
    char path[PATH_MAX];
    int descriptor;

    *record = NULL;
    if (resolve_file(device, name, path)) {
        return errno == ENOENT ? 0 : -1;
    }
    descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (descriptor < 0) {
        return -1;
    }
    *record = read_json_fd(descriptor);
    close(descriptor);
    return *record ? 1 : -1;
}

const char *json_string(const cJSON *record, const char *key) {
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(record, key));
}

int json_read_string(const cJSON *record,
                     const char *key,
                     size_t capacity,
                     char *value) {
    const char *text = json_string(record, key);

    if (!text || strlen(text) >= capacity) {
        errno = EINVAL;
        return -1;
    }
    strcpy(value, text);
    return 0;
}

int json_read_bool(const cJSON *record, const char *key, bool *value) {
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(record, key);

    if (!cJSON_IsBool(field)) {
        errno = EINVAL;
        return -1;
    }
    *value = cJSON_IsTrue(field);
    return 0;
}

cJSON *read_json_fd(int descriptor) {
    struct stat metadata;
    cJSON *record = NULL;
    size_t length;
    ssize_t count;
    char *bytes;

    if (fstat(descriptor, &metadata) || !S_ISREG(metadata.st_mode) ||
        metadata.st_size < 1 || metadata.st_size > MAX_JSON_SIZE) {
        errno = EINVAL;
        return NULL;
    }
    length = (size_t)metadata.st_size;
    bytes = malloc(length + 1);
    if (!bytes) {
        return NULL;
    }
    count = read_descriptor(descriptor, length + 1, bytes);
    if (count == (ssize_t)length && !memchr(bytes, 0, length)) {
        bytes[length] = 0;
        record = parse_json_object(bytes);
    } else if (count >= 0) {
        errno = EINVAL;
    }
    free(bytes);
    return record;
}

double json_number(const cJSON *record, const char *key) {
    return cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(record, key));
}
