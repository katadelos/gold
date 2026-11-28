#include <stdio.h>
#include <stdlib.h>

#include "cJSON.h"
#include "core/result.h"

int print_reply(cJSON *reply) {
    char *line = cJSON_PrintUnformatted(reply);
    int status =
        !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "success"));

    cJSON_Delete(reply);
    if (!line) {
        return 1;
    }
    if (puts(line) == EOF || fflush(stdout) == EOF) {
        status = 1;
    }
    free(line);
    return status;
}

int failure(const char *code, const char *message) {
    cJSON *reply = cJSON_CreateObject();

    reply_status(code, message, reply);
    return print_reply(reply);
}

void reply_status(const char *code, const char *message, cJSON *reply) {
    cJSON *error;

    cJSON_AddBoolToObject(reply, "success", message == NULL);
    if (!message) {
        return;
    }
    error = cJSON_AddObjectToObject(reply, "error");
    cJSON_AddStringToObject(error, "code", code);
    cJSON_AddStringToObject(error, "message", message);
}
