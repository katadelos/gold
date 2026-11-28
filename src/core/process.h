#ifndef GOLD_PROCESS_H
#define GOLD_PROCESS_H

#include <stddef.h>

extern int run_program(char *const arguments[], size_t capacity, char *output);
extern int run_program_timeout(char *const arguments[],
                               unsigned seconds,
                               size_t capacity,
                               char *output);

#endif
