#ifndef GOLD_STORAGE_H
#define GOLD_STORAGE_H

#include <limits.h>
#include <stddef.h>
#include <sys/types.h>

#include "cJSON.h"

extern int write_record(const char *path, const cJSON *record, mode_t mode);
extern int replace_file(const char *path,
                        const void *data,
                        size_t length,
                        mode_t mode);
extern int remove_file(const char *path);
extern int make_directory(const char *path, mode_t mode);
extern int copy_file(const char *source, const char *target, mode_t mode);
extern int copy_descriptor(int source, const char *target, mode_t mode);
extern int files_equal(const char *first, const char *second);
extern int remove_tree(const char *path);
extern int make_mutable(const char *path);
extern int make_immutable(const char *path);
extern int lock_operation(const char *path);
extern int join_path(const char *base, const char *name, char path[PATH_MAX]);
extern int parent_path(const char *path, char parent[PATH_MAX]);
extern int check_parent(const char *path);

#endif
