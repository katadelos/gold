#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif

#include "core/storage.h"

static int change_file_protection(const char *path, bool immutable) {
#ifdef __linux__
    struct stat metadata;
    int descriptor, flags, status;

    if (!immutable) {
        if (lstat(path, &metadata)) {
            return errno == ENOENT ? 0 : -1;
        }
        if (!S_ISREG(metadata.st_mode) && !S_ISDIR(metadata.st_mode)) {
            return 0;
        }
    }
    descriptor = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0) {
        return -1;
    }
    status = ioctl(descriptor, FS_IOC_GETFLAGS, &flags);
    if (status) {
        if (!immutable &&
            (errno == ENOTTY || errno == EOPNOTSUPP || errno == ENOSYS)) {
            status = 0;
        }
    } else {
        int desired = immutable ? flags | FS_IMMUTABLE_FL
                                : flags & ~(FS_IMMUTABLE_FL | FS_APPEND_FL);

        if (desired != flags) {
            status = ioctl(descriptor, FS_IOC_SETFLAGS, &desired);
            if (!status && immutable) {
                status = fsync(descriptor);
            }
        }
    }
    close(descriptor);
    return status;
#else
    (void)path;
    if (immutable) {
        errno = ENOSYS;
        return -1;
    }
    return 0;
#endif
}

int make_immutable(const char *path) {
    return change_file_protection(path, true);
}

int make_mutable(const char *path) {
    return change_file_protection(path, false);
}
