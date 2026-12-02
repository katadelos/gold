#include <errno.h>
#include <fcntl.h>
#include <libubox/uloop.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "core/process.h"

#define DEFAULT_COMMAND_TIMEOUT 120
#define MAX_COMMAND_TIMEOUT 86400
#define TERMINATION_GRACE_MS 1000
#define OUTPUT_CHUNK_SIZE 4096

struct command {
    struct uloop_process process;
    struct uloop_fd output;
    struct uloop_timeout deadline;
    char *buffer;
    size_t capacity;
    size_t used;
    program_output callback;
    void *user;
    int status;
    int error;
    bool exited;
    bool eof;
    bool terminating;
};

static bool command_complete(const struct command *command) {
    return command->exited && command->eof && !command->terminating;
}

static void finish_command(struct command *command) {
    if (command_complete(command)) {
        uloop_end();
    }
}

static void close_output(struct command *command) {
    if (command->output.fd >= 0) {
        uloop_fd_delete(&command->output);
        close(command->output.fd);
        command->output.fd = -1;
    }
    command->eof = true;
}

static void cancel_command(struct command *command, int error) {
    if (command->terminating) {
        return;
    }
    command->error = error;
    command->terminating = true;
    kill(-command->process.pid, SIGTERM);
    uloop_timeout_set(&command->deadline, TERMINATION_GRACE_MS);
}

static void command_timeout(struct uloop_timeout *deadline) {
    struct command *command =
        (void *)((char *)deadline - offsetof(struct command, deadline));

    if (!command->terminating) {
        cancel_command(command, ETIMEDOUT);
        return;
    }
    /* Kill the group even if its shell exited while descendants kept running.
     */
    kill(-command->process.pid, SIGKILL);
    close_output(command);
    command->terminating = false;
    finish_command(command);
}

static void command_exited(struct uloop_process *process, int status) {
    struct command *command = (void *)process;

    command->status = status;
    command->exited = true;
    finish_command(command);
}

static void command_output(struct uloop_fd *output, unsigned events) {
    struct command *command =
        (void *)((char *)output - offsetof(struct command, output));
    char bytes[OUTPUT_CHUNK_SIZE];
    ssize_t count = read(output->fd, bytes, sizeof(bytes));

    (void)events;
    if (count < 0) {
        if (errno != EAGAIN && errno != EINTR) {
            int error = errno;

            close_output(command);
            cancel_command(command, error);
        }
        return;
    }
    if (!count) {
        close_output(command);
        finish_command(command);
        return;
    }
    if (command->callback) {
        command->callback(bytes, (size_t)count, command->user);
        return;
    }
    if ((size_t)count >= command->capacity - command->used ||
        memchr(bytes, 0, (size_t)count)) {
        close_output(command);
        cancel_command(command, EOVERFLOW);
        return;
    }
    memcpy(command->buffer + command->used, bytes, (size_t)count);
    command->used += (size_t)count;
    command->buffer[command->used] = 0;
}

static void execute_command(char *const arguments[],
                            int stream[2],
                            bool capture_stderr) {
    int input = open("/dev/null", O_RDONLY);
    int output = stream[1] >= 0 ? stream[1] : STDERR_FILENO;

    signal(SIGPIPE, SIG_DFL);
    if (setpgid(0, 0) || input < 0 || dup2(input, STDIN_FILENO) < 0 ||
        dup2(output, STDOUT_FILENO) < 0 ||
        (capture_stderr && dup2(output, STDERR_FILENO) < 0)) {
        _exit(126);
    }
    if (input != STDIN_FILENO) {
        close(input);
    }
    if (stream[0] >= 0) {
        close(stream[0]);
        close(stream[1]);
    }
    execv(arguments[0], arguments);
    _exit(127);
}

static int run_command(char *const arguments[],
                       unsigned seconds,
                       size_t capacity,
                       char *output,
                       program_output callback,
                       void *user) {
    struct command command = {
        .process.cb = command_exited,
        .output = {.fd = -1, .cb = command_output},
        .deadline.cb = command_timeout,
        .buffer = output,
        .capacity = capacity,
        .callback = callback,
        .user = user,
        .eof = output == NULL && callback == NULL,
    };
    int stream[2] = {-1, -1};
    bool cancelled = uloop_cancelled;

    if (!seconds || seconds > MAX_COMMAND_TIMEOUT || (output && !capacity) ||
        (output && callback)) {
        errno = EINVAL;
        return -1;
    }
    if ((output || callback) && pipe(stream)) {
        return -1;
    }
    command.process.pid = fork();
    if (!command.process.pid) {
        execute_command(arguments, stream, callback != NULL);
    }
    if (command.process.pid < 0) {
        int error = errno;

        if (output || callback) {
            close(stream[0]);
            close(stream[1]);
        }
        errno = error;
        return -1;
    }
    if (output || callback) {
        close(stream[1]);
        command.output.fd = stream[0];
        if (output) {
            output[0] = 0;
        }
    }
    setpgid(command.process.pid, command.process.pid);
    uloop_process_add(&command.process);
    uloop_timeout_set(&command.deadline, (int)seconds * 1000);
    if ((output || callback) &&
        uloop_fd_add(&command.output, ULOOP_READ | ULOOP_ERROR_CB)) {
        cancel_command(&command, errno);
    }
    while (!command_complete(&command)) {
        uloop_run();
        if (!command_complete(&command)) {
            cancelled = true;
            cancel_command(&command, ECANCELED);
        }
    }
    /* A synchronous command may run inside an Oxygen callback. Its completion
     * ends only the inner loop; caller cancellation must still propagate. */
    uloop_cancelled = cancelled;
    uloop_timeout_cancel(&command.deadline);
    close_output(&command);
    if (command.error) {
        errno = command.error;
        fprintf(stderr, "%s: %s\n", arguments[0], strerror(command.error));
        return -1;
    }
    return WIFEXITED(command.status) && !WEXITSTATUS(command.status) ? 0 : -1;
}

int run_program_timeout(char *const arguments[],
                        unsigned seconds,
                        size_t capacity,
                        char *output) {
    return run_command(arguments, seconds, capacity, output, NULL, NULL);
}

int run_program_stream_timeout(char *const arguments[],
                               unsigned seconds,
                               program_output callback,
                               void *user) {
    if (!callback) {
        errno = EINVAL;
        return -1;
    }
    return run_command(arguments, seconds, 0, NULL, callback, user);
}

int run_program(char *const arguments[], size_t capacity, char *output) {
    return run_program_timeout(arguments,
                               DEFAULT_COMMAND_TIMEOUT,
                               capacity,
                               output);
}
