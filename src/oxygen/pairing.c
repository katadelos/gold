#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/json.h"
#include "core/storage.h"
#include "gold.h"
#include "oxygen/pairing.h"
#include "platform/device.h"

enum {
    SSH_KEY_LENGTH = 68,
    AUTHORIZED_KEYS_CAPACITY = 1024 * 1024
};

static const char ssh_key_prefix[] = "ssh-ed25519 ";

bool valid_pairing_session(const char *session) {
    return session && strlen(session) == PAIRING_SESSION_LENGTH &&
           strspn(session, "0123456789abcdef") == PAIRING_SESSION_LENGTH;
}

static bool valid_public_key(const char *key) {
    static const char base64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";

    if (!key || strncmp(key, ssh_key_prefix, sizeof(ssh_key_prefix) - 1) ||
        strpbrk(key, "\r\n")) {
        return false;
    }
    key += sizeof(ssh_key_prefix) - 1;
    return strcspn(key, " \t") == SSH_KEY_LENGTH &&
           strspn(key, base64) == SSH_KEY_LENGTH;
}

static int parse_pairing(const cJSON *record, struct pairing *pairing) {
    const char *session = json_string(record, "session");
    const char *key = json_string(record, "publicKey");

    if (json_number(record, "schema") != 1 || !valid_pairing_session(session) ||
        !valid_public_key(key)) {
        errno = EINVAL;
        return -1;
    }
    strcpy(pairing->session, session);
    snprintf(pairing->public_key,
             sizeof(pairing->public_key),
             "%s%.*s oxygen-%s",
             ssh_key_prefix,
             SSH_KEY_LENGTH,
             key + sizeof(ssh_key_prefix) - 1,
             session);

    pairing->finished = false;
    return 0;
}

int read_pairing_file(const char *path, struct pairing *pairing) {
    int descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

    if (descriptor < 0) {
        return errno == ENOENT ? 0 : -1;
    }
    cJSON *record = read_json_fd(descriptor);

    close(descriptor);
    if (!record) {
        return -1;
    }
    int status = parse_pairing(record, pairing);

    cJSON_Delete(record);
    return status ? -1 : 1;
}

int load_pairing(const struct device *device,
                 const char *expected,
                 struct pairing *pairing) {
    cJSON *record;
    int found = read_record(device, GOLD "/oxygen.json", &record);

    if (found <= 0) {
        return found;
    }
    int status = parse_pairing(record, pairing);

    cJSON_Delete(record);
    if (status || (expected && strcmp(expected, pairing->session))) {
        errno = EINVAL;
        return -1;
    }
    found = read_record(device, GOLD "/setup-pending.json", &record);
    const char *session = json_string(record, "session");

    if (found > 0 && !session) {
        errno = EINVAL;
        found = -1;
    }
    pairing->finished =
        !found || (session && strcmp(session, pairing->session));
    cJSON_Delete(record);
    return found < 0 ? -1 : 1;
}

/* Publish pending before pairing. A restart must never mistake a newly
 * enrolled computer for a completed setup. */
int save_pairing(const struct pairing *pairing) {
    cJSON *record = cJSON_CreateObject();
    int status = -1;

    if (cJSON_AddStringToObject(record, "session", pairing->session) &&
        !write_record(GOLD "/setup-pending.json", record, 0600) &&
        cJSON_AddNumberToObject(record, "schema", 1) &&
        cJSON_AddStringToObject(record, "publicKey", pairing->public_key)) {
        status = write_record(GOLD "/oxygen.json", record, 0600);
    }
    cJSON_Delete(record);
    return status;
}

int publish_pairing(const struct pairing *pairing) {
    const struct device device = {.root = "/"};
    cJSON *existing;
    int found = read_record(&device, "/mnt/us/.oxygen-pairing.json", &existing);

    if (found < 0) {
        return -1;
    }
    if (found && pairing->finished) {
        const char *session = json_string(existing, "session");
        bool matches = json_number(existing, "schema") == 1 && session &&
                       !strcmp(session, pairing->session);
        cJSON_Delete(existing);
        return matches ? 0 : -1;
    }
    cJSON_Delete(existing);
    cJSON *record = cJSON_CreateObject();
    int status = -1;

    if (cJSON_AddNumberToObject(record, "schema", 1) &&
        cJSON_AddStringToObject(record, "session", pairing->session)) {
        status = write_record("/mnt/us/.oxygen-pairing.json", record, 0644);
    }
    cJSON_Delete(record);
    return status;
}

int stage_pairing(const struct pairing *pairing) {
    const char *path = "/mnt/us/supernet/authorized_keys";
    char *keys = calloc(1, AUTHORIZED_KEYS_CAPACITY);
    int status = -1;

    if (!keys) {
        return -1;
    }
    if (make_directory("/mnt/us/supernet", 0700)) {
        goto free_keys;
    }
    if (read_text(path, AUTHORIZED_KEYS_CAPACITY, keys) && errno != ENOENT) {
        goto free_keys;
    }
    size_t key_length = strlen(pairing->public_key);

    for (const char *line = keys; *line;) {
        size_t length = strcspn(line, "\n");

        if (length == key_length &&
            !memcmp(line, pairing->public_key, length)) {
            goto save_record;
        }
        line += length;
        if (*line) {
            line++;
        }
    }
    size_t used = strlen(keys);
    int added = snprintf(keys + used,
                         AUTHORIZED_KEYS_CAPACITY - used,
                         "%s%s\n",
                         used && keys[used - 1] != '\n' ? "\n" : "",
                         pairing->public_key);

    if (added < 0 || (size_t)added >= AUTHORIZED_KEYS_CAPACITY - used) {
        errno = EFBIG;
        goto free_keys;
    }
    if (replace_file(path, keys, used + (size_t)added, 0600)) {
        goto free_keys;
    }
save_record:
    status = save_pairing(pairing);
free_keys:
    free(keys);
    return status;
}
