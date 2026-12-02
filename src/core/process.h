#ifndef GOLD_PROCESS_H
#define GOLD_PROCESS_H

#include <stddef.h>

typedef void (*program_output)(const char *bytes, size_t count, void *user);

extern int run_program(char *const arguments[], size_t capacity, char *output);
extern int run_program_timeout(char *const arguments[],
                               unsigned seconds,
                               size_t capacity,
                               char *output);
extern int run_program_stream_timeout(char *const arguments[],
                                      unsigned seconds,
                                      program_output callback,
                                      void *user);

#endif
