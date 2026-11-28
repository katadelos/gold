#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/files.h"
#include "platform/device.h"

#define MAX_SYMLINK_DEPTH 40

/* Firmware images often contain sh -> /bin/busybox. Resolve that link
 * inside the selected image just as the Kindle kernel would. */
int resolve_file(const struct device *device,
                 const char *absolute,
                 char path[PATH_MAX]) {
    char pending[PATH_MAX];
    size_t base;
    unsigned link_count = 0;

    if (absolute[0] != '/' || strlen(absolute) >= PATH_MAX) {
        errno = EINVAL;
        return -1;
    }
    strcpy(path, device->root);
    base = strlen(path);
    strcpy(pending, absolute);
    while (pending[0]) {
        char remainder[PATH_MAX];
        char *component = pending + strspn(pending, "/");
        size_t size = strcspn(component, "/");

        if (!size) {
            break;
        }
        strcpy(remainder, component + size);
        component[size] = 0;
        if (!strcmp(component, "..")) {
            if (strlen(path) > base) {
                char *slash = strrchr(path, '/');

                if (slash == path) {
                    path[1] = 0;
                } else {
                    *slash = 0;
                }
            }
        } else if (strcmp(component, ".")) {
            struct stat metadata;
            size_t used = strlen(path);
            size_t offset = used + (path[used - 1] != '/');

            if (offset + size >= PATH_MAX) {
                errno = ENAMETOOLONG;
                return -1;
            }
            path[used] = '/';
            memcpy(path + offset, component, size + 1);
            if (lstat(path, &metadata)) {
                return -1;
            }
            if (S_ISLNK(metadata.st_mode)) {
                ssize_t count;

                if (++link_count > MAX_SYMLINK_DEPTH) {
                    errno = ELOOP;
                    return -1;
                }
                count = readlink(path, pending, sizeof(pending));
                if (count < 0) {
                    return -1;
                }
                if ((size_t)count + strlen(remainder) >= sizeof(pending)) {
                    errno = ENAMETOOLONG;
                    return -1;
                }
                path[pending[0] == '/' ? base : used] = 0;
                strcpy(pending + count, remainder);
                continue;
            }
        }
        strcpy(pending, remainder);
    }
    return 0;
}

int file_present(const struct device *device, const char *name) {
    char path[PATH_MAX];

    if (!resolve_file(device, name, path)) {
        return 1;
    }
    return errno == ENOENT ? 0 : -1;
}

int path_present(const char *path) {
    if (!access(path, F_OK)) {
        return 1;
    }
    return errno == ENOENT ? 0 : -1;
}

int read_text(const char *path, size_t capacity, char *buffer) {
    FILE *file = fopen(path, "rb");
    size_t count;
    int error;

    if (!file) {
        return -1;
    }
    count = fread(buffer, 1, capacity, file);
    error = ferror(file) ? EIO : 0;
    if (count == capacity) {
        error = EFBIG;
    } else if (memchr(buffer, 0, count)) {
        error = EINVAL;
    } else {
        buffer[count] = 0;
    }
    if (fclose(file) && !error) {
        error = errno;
    }
    errno = error;
    return error ? -1 : 0;
}

ssize_t read_descriptor(int descriptor, size_t capacity, void *buffer) {
    unsigned char *bytes = buffer;
    size_t used = 0;

    while (used < capacity) {
        ssize_t count = read(descriptor, bytes + used, capacity - used);

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0) {
            return -1;
        }
        if (!count) {
            break;
        }
        used += (size_t)count;
    }
    return (ssize_t)used;
}

int write_descriptor(int descriptor, const void *data, size_t length) {
    const unsigned char *bytes = data;

    while (length) {
        ssize_t count = write(descriptor, bytes, length);

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            if (!count) {
                errno = EIO;
            }
            return -1;
        }
        bytes += count;
        length -= (size_t)count;
    }
    return 0;
}
