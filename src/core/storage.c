#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libubox/utils.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/storage.h"

#define FILE_BUFFER_SIZE 32768

struct atomic_file {
    const char *target;
    char temporary[PATH_MAX];
    int descriptor;
};

struct compared_file {
    const char *path;
    int descriptor;
    struct stat metadata;
    ssize_t count;
};

static int sync_parent(const char *path) {
    char parent[PATH_MAX];
    int descriptor, status;

    if (parent_path(path, parent)) {
        return -1;
    }
    descriptor = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0) {
        return -1;
    }
    status = fsync(descriptor);
    close(descriptor);
    return status;
}

static int begin_atomic_file(const char *target, struct atomic_file *file) {
    int length;

    *file = (struct atomic_file){.target = target, .descriptor = -1};
    length =
        snprintf(file->temporary, sizeof(file->temporary), "%s.XXXXXX", target);
    if (length < 0 || (size_t)length >= sizeof(file->temporary)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    file->descriptor = mkstemp(file->temporary);
    return file->descriptor < 0 ? -1 : 0;
}

static int commit_atomic_file(mode_t mode, struct atomic_file *file) {
    int descriptor = file->descriptor;

    if (fchmod(descriptor, mode) || fsync(descriptor)) {
        return -1;
    }
    file->descriptor = -1;
    if (close(descriptor) || make_mutable(file->target) ||
        rename(file->temporary, file->target)) {
        return -1;
    }
    file->temporary[0] = 0;
    return sync_parent(file->target);
}

static int finish_atomic_file(int status,
                              mode_t mode,
                              struct atomic_file *file) {
    int error;

    if (!status) {
        status = commit_atomic_file(mode, file);
    }
    error = errno;
    if (file->descriptor >= 0) {
        close(file->descriptor);
    }
    if (*file->temporary) {
        unlink(file->temporary);
    }
    errno = error;
    return status;
}

static int existing_contents(const char *path,
                             const void *data,
                             size_t length,
                             mode_t mode) {
    struct stat metadata;
    unsigned char buffer[FILE_BUFFER_SIZE];
    const unsigned char *bytes = data;
    int status = -1;
    int descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);

    if (descriptor < 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (fstat(descriptor, &metadata) || !S_ISREG(metadata.st_mode)) {
        goto close_file;
    }
    status = 0;
    if (metadata.st_size < 0 || (size_t)metadata.st_size != length) {
        goto close_file;
    }
    while (length) {
        size_t size = length < sizeof(buffer) ? length : sizeof(buffer);
        ssize_t count = read_descriptor(descriptor, size, buffer);

        if (count < 0 || (size_t)count != size) {
            status = -1;
            goto close_file;
        }
        if (memcmp(bytes, buffer, (size_t)count)) {
            goto close_file;
        }
        bytes += count;
        length -= (size_t)count;
    }
    status = 1;
    if (make_mutable(path) ||
        ((metadata.st_mode & 07777) != mode &&
         (fchmod(descriptor, mode) || fsync(descriptor)))) {
        status = -1;
    }
close_file:
    close(descriptor);
    return status;
}

int replace_file(const char *path,
                 const void *data,
                 size_t length,
                 mode_t mode) {
    struct atomic_file file;
    int equal, status;

    if (check_parent(path)) {
        return -1;
    }
    equal = existing_contents(path, data, length, mode);
    if (equal) {
        return equal > 0 ? 0 : -1;
    }
    if (begin_atomic_file(path, &file)) {
        return -1;
    }
    status = write_descriptor(file.descriptor, data, length);
    return finish_atomic_file(status, mode, &file);
}

int write_record(const char *path, const cJSON *record, mode_t mode) {
    char *text = cJSON_PrintUnformatted(record);
    int status;

    if (!text) {
        errno = ENOMEM;
        return -1;
    }
    status = replace_file(path, text, strlen(text), mode);
    free(text);
    return status;
}

int remove_file(const char *path) {
    if (check_parent(path)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (make_mutable(path)) {
        return -1;
    }
    if (unlink(path)) {
        return errno == ENOENT ? 0 : -1;
    }
    return sync_parent(path);
}

int join_path(const char *base, const char *name, char path[PATH_MAX]) {
    int count = snprintf(path, PATH_MAX, "%s/%s", base, name);

    if (count < 0 || count >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

int parent_path(const char *path, char parent[PATH_MAX]) {
    char *slash;

    if (strlen(path) >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(parent, path);
    slash = strrchr(parent, '/');
    if (!slash) {
        errno = EINVAL;
        return -1;
    }
    slash[slash == parent ? 1 : 0] = 0;
    return 0;
}

int check_parent(const char *path) {
    char parent[PATH_MAX];
    struct stat metadata;

    if (path[0] != '/' || strlen(path) >= sizeof(parent)) {
        errno = EINVAL;
        return -1;
    }
    strcpy(parent, path);
    for (char *cursor = parent + 1; *cursor; cursor++) {
        if (*cursor != '/') {
            continue;
        }
        *cursor = 0;
        if (lstat(parent, &metadata)) {
            return -1;
        }
        if (!S_ISDIR(metadata.st_mode)) {
            errno = ENOTDIR;
            return -1;
        }
        *cursor = '/';
    }
    return 0;
}

int make_directory(const char *path, mode_t mode) {
    char part[PATH_MAX];
    struct stat metadata;

    if (path[0] != '/' || strlen(path) >= sizeof(part)) {
        errno = EINVAL;
        return -1;
    }
    strcpy(part, path);
    for (char *cursor = part + 1;; cursor++) {
        char separator = *cursor;

        if (*cursor && *cursor != '/') {
            continue;
        }
        *cursor = 0;
        if (mkdir(part, mode) && errno != EEXIST) {
            return -1;
        }
        if (lstat(part, &metadata) || !S_ISDIR(metadata.st_mode)) {
            errno = ENOTDIR;
            return -1;
        }
        *cursor = separator;
        if (!separator) {
            return 0;
        }
    }
}

static int copy_contents(int source, int target) {
    char buffer[FILE_BUFFER_SIZE];
    ssize_t count;

    while ((count = read_descriptor(source, sizeof(buffer), buffer)) > 0) {
        if (write_descriptor(target, buffer, (size_t)count)) {
            return -1;
        }
    }
    return count < 0 ? -1 : 0;
}

int copy_descriptor(int source, const char *target, mode_t mode) {
    struct atomic_file file;
    struct stat metadata;
    int status;

    if (check_parent(target) || fstat(source, &metadata) ||
        !S_ISREG(metadata.st_mode)) {
        return -1;
    }
    if (begin_atomic_file(target, &file)) {
        return -1;
    }
    status = copy_contents(source, file.descriptor);
    return finish_atomic_file(status, mode, &file);
}

int copy_file(const char *source, const char *target, mode_t mode) {
    int descriptor, status;

    if (check_parent(source)) {
        return -1;
    }
    descriptor = open(source, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0) {
        return -1;
    }
    status = copy_descriptor(descriptor, target, mode);
    close(descriptor);
    return status;
}

int files_equal(const char *first, const char *second) {
    struct compared_file files[] = {
        {.path = first, .descriptor = -1},
        {.path = second, .descriptor = -1},
    };

    char buffers[ARRAY_SIZE(files)][FILE_BUFFER_SIZE];
    int result = -1;

    for (size_t index = 0; index < ARRAY_SIZE(files); index++) {
        struct compared_file *file = &files[index];

        file->descriptor =
            open(file->path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (file->descriptor < 0) {
            result = errno == ENOENT ? 0 : -1;
            goto close_files;
        }
    }
    if (fstat(files[0].descriptor, &files[0].metadata) ||
        fstat(files[1].descriptor, &files[1].metadata) ||
        !S_ISREG(files[0].metadata.st_mode) ||
        !S_ISREG(files[1].metadata.st_mode)) {
        goto close_files;
    }
    result = 0;
    if (files[0].metadata.st_size != files[1].metadata.st_size) {
        goto close_files;
    }
    do {
        for (size_t index = 0; index < ARRAY_SIZE(files); index++) {
            struct compared_file *file = &files[index];

            file->count = read_descriptor(file->descriptor,
                                          sizeof(buffers[index]),
                                          buffers[index]);
            if (file->count < 0) {
                result = -1;
                goto close_files;
            }
        }
        result = files[0].count == files[1].count &&
                 !memcmp(buffers[0], buffers[1], (size_t)files[0].count);
    } while (result && files[0].count);
close_files:
    for (size_t index = 0; index < ARRAY_SIZE(files); index++) {
        if (files[index].descriptor >= 0) {
            close(files[index].descriptor);
        }
    }
    return result;
}

int remove_tree(const char *path) {
    struct stat metadata;
    char child[PATH_MAX];
    DIR *directory;
    int status = -1;

    if (check_parent(path)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (lstat(path, &metadata)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (make_mutable(path)) {
        return -1;
    }
    if (!S_ISDIR(metadata.st_mode)) {
        return remove_file(path);
    }
    directory = opendir(path);
    if (!directory) {
        return -1;
    }
    for (;;) {
        struct dirent *entry;

        errno = 0;
        entry = readdir(directory);
        if (!entry) {
            status = errno ? -1 : 0;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        if (join_path(path, entry->d_name, child) || remove_tree(child)) {
            break;
        }
    }
    closedir(directory);
    if (status) {
        return status;
    }
    if (rmdir(path)) {
        return -1;
    }
    return sync_parent(path);
}

int lock_operation(const char *path) {
    int descriptor;

    if (check_parent(path)) {
        return -1;
    }
    descriptor = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor < 0) {
        return -1;
    }
    if (flock(descriptor, LOCK_EX | LOCK_NB)) {
        close(descriptor);
        return -1;
    }
    return descriptor;
}
