#ifndef GOLD_RESULT_H
#define GOLD_RESULT_H

#include "cJSON.h"

extern int print_reply(cJSON *reply);
extern int failure(const char *code, const char *message);
extern void reply_status(const char *code, const char *message, cJSON *reply);

#endif
