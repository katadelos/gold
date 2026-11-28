#ifndef GOLD_FILES_H
#define GOLD_FILES_H

#include <limits.h>
#include <stddef.h>
#include <sys/types.h>

struct device;

extern int resolve_file(const struct device *device,
                        const char *name,
                        char path[PATH_MAX]);
extern int read_text(const char *path, size_t capacity, char *buffer);
extern int file_present(const struct device *device, const char *name);
extern int path_present(const char *path);
extern ssize_t read_descriptor(int descriptor, size_t capacity, void *buffer);
extern int write_descriptor(int descriptor, const void *data, size_t length);

#endif
