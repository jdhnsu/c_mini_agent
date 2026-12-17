#define _POSIX_C_SOURCE 200809L
/* Linux model-facing tools: bash plus bounded read-only filesystem tools. */
#include "ma_tools_linux.h"
#include "ma_tool_args.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char bash_schema[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"command\":{\"type\":\"string\",\"description\":\"Bash command to execute\"},"
    "\"cwd\":{\"type\":\"string\"},"
    "\"timeout_ms\":{\"type\":\"integer\",\"minimum\":1000,\"maximum\":600000},"
    "\"max_output\":{\"type\":\"integer\",\"minimum\":256,\"maximum\":32768}},"
    "\"required\":[\"command\"]}";
static const char read_schema[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\"},"
    "\"offset\":{\"type\":\"integer\",\"minimum\":1},"
    "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2000}},"
    "\"required\":[\"path\"]}";
static const char list_schema[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\"},"
    "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1000}},"
    "\"required\":[\"path\"]}";
static const char search_schema[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"pattern\":{\"type\":\"string\"},"
    "\"path\":{\"type\":\"string\"},"
    "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":200}},"
    "\"required\":[\"pattern\",\"path\"]}";

static uint32_t millis_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u +
                       (uint32_t)ts.tv_nsec / 1000000u);
}

static ma_status error_text(char *out, uint32_t cap, const char *text)
{
    if (!out || !cap) return MA_ERR_INVAL;
    snprintf(out, cap, "%s", text);
    return MA_ERR_INVAL;
}

static ma_status parse_bash(ma_linux_bash *b, const uint8_t *args,
                            uint32_t len, char *error, uint32_t error_cap)
{
    ma_status st;
    st = ma_tool_args_string(args, len, "command", true,
                             b->command, sizeof(b->command));
    if (st != MA_OK || !b->command[0])
        return error_text(error, error_cap, "command must be a non-empty string");
    st = ma_tool_args_string(args, len, "cwd", false, b->cwd, sizeof(b->cwd));
    if (st != MA_OK) return error_text(error, error_cap, "cwd must be a string");
    if (!b->cwd[0]) strcpy(b->cwd, ".");
    st = ma_tool_args_u32(args, len, "timeout_ms", false, 120000, &b->timeout_ms);
    if (st != MA_OK || b->timeout_ms < 1000 || b->timeout_ms > 600000)
        return error_text(error, error_cap,
                          "timeout_ms must be between 1000 and 600000");
    st = ma_tool_args_u32(args, len, "max_output", false, 16384, &b->max_output);
    if (st != MA_OK || b->max_output < 256 ||
        b->max_output > MA_BASH_OUTPUT_MAX)
        return error_text(error, error_cap,
                          "max_output must be between 256 and 32768");
    return MA_OK;
}

static ma_status bash_validate(void *user, const uint8_t *args, uint32_t len,
                               char *error, uint32_t error_cap)
{
    ma_linux_tools *host = (ma_linux_tools *)user;
    return parse_bash(&host->bash, args, len, error, error_cap);
}

static ma_status bash_start(void *user, const uint8_t *args, uint32_t len,
                            ma_tool_io *io)
{
    ma_linux_tools *host = (ma_linux_tools *)user;
    ma_linux_bash *b = &host->bash;
    int fds[2];
    int flags;
    char error[128];
    ma_status st;
    pid_t pid;
    if (b->active) return MA_ERR_BUSY;
    st = parse_bash(b, args, len, error, sizeof(error));
    if (st != MA_OK) return st;
    if (pipe(fds) != 0) return MA_ERR_NET;
    pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return MA_ERR_NET;
    }
    if (pid == 0) {
        (void)setsid();
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0 ||
            dup2(fds[1], STDERR_FILENO) < 0) _exit(126);
        close(fds[1]);
        if (chdir(b->cwd) != 0) {
            dprintf(STDERR_FILENO, "bash: cannot chdir: %s\n", strerror(errno));
            _exit(127);
        }
        execl("/bin/bash", "bash", "-lc", b->command, (char *)NULL);
        dprintf(STDERR_FILENO, "bash: exec failed: %s\n", strerror(errno));
        _exit(127);
    }
    close(fds[1]);
    flags = fcntl(fds[0], F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
    b->pid = (int32_t)pid;
    b->pipe_fd = fds[0];
    b->active = 1;
    b->timed_out = 0;
    b->term_sent = 0;
    b->truncated = 0;
    b->exit_code = 0;
    b->output_len = 0;
    b->progress_off = 0;
    b->started_ms = millis_now();
    io->progress = 1;
    io->elapsed_ms = 0;
    io->out_len = (uint32_t)snprintf((char *)io->out, io->out_cap,
                                     "$ %s\n", b->command);
    if (io->out_len >= io->out_cap) io->out_len = io->out_cap - 1;
    return MA_AGAIN;
}

static void bash_copy_final(ma_linux_bash *b, ma_tool_io *io)
{
    int n = snprintf((char *)io->out, io->out_cap,
                     "exit_code=%d timeout=%u truncated=%u elapsed_ms=%u\n",
                     b->exit_code, b->timed_out, b->truncated,
                     io->elapsed_ms);
    uint32_t used;
    uint32_t remaining;
    if (n < 0) n = 0;
    used = (uint32_t)n < io->out_cap ? (uint32_t)n : io->out_cap - 1;
    remaining = io->out_cap > used ? io->out_cap - used : 0;
    if (remaining > b->output_len) remaining = b->output_len;
    if (remaining) memcpy(io->out + used, b->output, remaining);
    io->out_len = used + remaining;
    io->progress = 0;
    io->exit_code = b->exit_code;
    io->truncated = b->truncated || remaining < b->output_len;
}

static ma_status bash_poll(void *user, ma_tool_io *io)
{
    ma_linux_tools *host = (ma_linux_tools *)user;
    ma_linux_bash *b = &host->bash;
    uint8_t chunk[512];
    ssize_t n = 0;
    int status = 0;
    pid_t waited;
    uint32_t elapsed = millis_now() - b->started_ms;
    io->elapsed_ms = elapsed;
    io->exit_code = b->exit_code;
    if (!b->active) return MA_ERR_STATE;

    if (elapsed > b->timeout_ms && !b->timed_out) {
        b->timed_out = 1;
        b->term_sent = 1;
        (void)kill(-(pid_t)b->pid, SIGTERM);
    } else if (b->timed_out && b->term_sent &&
               elapsed > b->timeout_ms + 1000) {
        (void)kill(-(pid_t)b->pid, SIGKILL);
        b->term_sent = 0;
    }

    n = read(b->pipe_fd, chunk, sizeof(chunk));
    if (n > 0) {
        uint32_t room = b->max_output > b->output_len ?
                         b->max_output - b->output_len : 0;
        uint32_t copy = (uint32_t)n > room ? room : (uint32_t)n;
        if (copy) {
            memcpy(b->output + b->output_len, chunk, copy);
            b->output_len += copy;
        }
        if ((uint32_t)n > copy) b->truncated = 1;
        {
            uint32_t emit = (uint32_t)n > io->out_cap ?
                            io->out_cap : (uint32_t)n;
            memcpy(io->out, chunk, emit);
            io->out_len = emit;
        }
        io->progress = 1;
        io->truncated = b->truncated;
        return MA_AGAIN;
    }
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
        errno != EINTR)
        return MA_ERR_NET;

    waited = waitpid((pid_t)b->pid, &status, WNOHANG);
    if (waited == 0) return MA_AGAIN;
    if (waited < 0 && errno == EINTR) return MA_AGAIN;
    if (waited < 0) {
        b->exit_code = 1;
    } else if (WIFEXITED(status)) {
        b->exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        b->exit_code = 128 + WTERMSIG(status);
    } else {
        return MA_AGAIN;
    }
    close(b->pipe_fd);
    b->pipe_fd = -1;
    b->active = 0;
    if (b->timed_out) b->exit_code = 124;
    bash_copy_final(b, io);
    return MA_OK;
}

static void bash_cancel(void *user)
{
    ma_linux_tools *host = (ma_linux_tools *)user;
    ma_linux_bash *b = &host->bash;
    int status;
    if (!b->active) return;
    (void)kill(-(pid_t)b->pid, SIGTERM);
    (void)kill(-(pid_t)b->pid, SIGKILL);
    (void)waitpid((pid_t)b->pid, &status, 0);
    if (b->pipe_fd >= 0) close(b->pipe_fd);
    b->pipe_fd = -1;
    b->active = 0;
}

static ma_status read_validate(void *user, const uint8_t *args, uint32_t len,
                               char *error, uint32_t error_cap)
{
    char path[512];
    uint32_t offset, limit;
    ma_status st;
    (void)user;
    st = ma_tool_args_string(args, len, "path", true, path, sizeof(path));
    if (st != MA_OK || !path[0])
        return error_text(error, error_cap, "path must be a non-empty string");
    st = ma_tool_args_u32(args, len, "offset", false, 1, &offset);
    if (st != MA_OK || offset == 0)
        return error_text(error, error_cap, "offset must be a positive integer");
    st = ma_tool_args_u32(args, len, "limit", false, 200, &limit);
    if (st != MA_OK || limit == 0 || limit > 2000)
        return error_text(error, error_cap, "limit must be between 1 and 2000");
    return MA_OK;
}

static ma_status append_out(ma_tool_io *io, const char *data, uint32_t len)
{
    if (io->out_len + len > io->out_cap) {
        io->truncated = 1;
        len = io->out_cap - io->out_len;
    }
    memcpy(io->out + io->out_len, data, len);
    io->out_len += len;
    return io->truncated ? MA_AGAIN : MA_OK;
}

static ma_status read_file(void *user, const uint8_t *args, uint32_t len,
                           ma_tool_io *io)
{
    char path[512], line[4096];
    uint32_t offset = 1, limit = 200, number = 0;
    FILE *file;
    (void)user;
    if (ma_tool_args_string(args, len, "path", true, path, sizeof(path)) != MA_OK ||
        ma_tool_args_u32(args, len, "offset", false, 1, &offset) != MA_OK ||
        ma_tool_args_u32(args, len, "limit", false, 200, &limit) != MA_OK)
        return MA_ERR_INVAL;
    file = fopen(path, "rb");
    if (!file) return MA_ERR_TOOL;
    while (number + 1 < offset && fgets(line, sizeof(line), file)) number++;
    while (fgets(line, sizeof(line), file) && limit > 0 && !io->truncated) {
        char prefix[24];
        int pn = snprintf(prefix, sizeof(prefix), "%u: ", ++number);
        if (append_out(io, prefix, (uint32_t)pn) != MA_OK ||
            append_out(io, line, (uint32_t)strlen(line)) != MA_OK)
            break;
        limit--;
    }
    if (ferror(file)) io->truncated = 1;
    fclose(file);
    return MA_OK;
}

static ma_status list_validate(void *user, const uint8_t *args, uint32_t len,
                               char *error, uint32_t error_cap)
{
    char path[512];
    uint32_t limit;
    (void)user;
    if (ma_tool_args_string(args, len, "path", true, path, sizeof(path)) != MA_OK)
        return error_text(error, error_cap, "path must be a string");
    if (ma_tool_args_u32(args, len, "limit", false, 200, &limit) != MA_OK ||
        !limit || limit > 1000)
        return error_text(error, error_cap, "limit must be between 1 and 1000");
    return MA_OK;
}

static ma_status list_dir(void *user, const uint8_t *args, uint32_t len,
                          ma_tool_io *io)
{
    char path[512], full[1080], row[1080];
    uint32_t limit;
    struct dirent *de;
    DIR *dir;
    (void)user;
    if (ma_tool_args_string(args, len, "path", true, path, sizeof(path)) != MA_OK ||
        ma_tool_args_u32(args, len, "limit", false, 200, &limit) != MA_OK)
        return MA_ERR_INVAL;
    dir = opendir(path);
    if (!dir) return MA_ERR_TOOL;
    while (limit && (de = readdir(dir)) != NULL) {
        struct stat sb;
        int n;
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        n = snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(full)) continue;
        n = stat(full, &sb) == 0 ?
            snprintf(row, sizeof(row), "%c %s\n",
                     S_ISDIR(sb.st_mode) ? 'D' : 'F', de->d_name) :
            snprintf(row, sizeof(row), "? %s\n", de->d_name);
        if (append_out(io, row, (uint32_t)n) != MA_OK) break;
        limit--;
    }
    closedir(dir);
    return MA_OK;
}

static ma_status search_validate(void *user, const uint8_t *args, uint32_t len,
                                 char *error, uint32_t error_cap)
{
    char pattern[256], path[512];
    uint32_t limit;
    (void)user;
    if (ma_tool_args_string(args, len, "pattern", true,
                            pattern, sizeof(pattern)) != MA_OK || !pattern[0])
        return error_text(error, error_cap,
                          "pattern must be a non-empty string");
    if (ma_tool_args_string(args, len, "path", true,
                            path, sizeof(path)) != MA_OK || !path[0])
        return error_text(error, error_cap,
                          "path must be a non-empty string");
    if (ma_tool_args_u32(args, len, "limit", false, 100, &limit) != MA_OK ||
        !limit || limit > 200)
        return error_text(error, error_cap, "limit must be between 1 and 200");
    return MA_OK;
}

static ma_status search_file(const char *path, const char *pattern,
                             uint32_t *limit, ma_tool_io *io)
{
    FILE *file = fopen(path, "rb");
    char line[4096];
    uint32_t number = 0;
    if (!file) return MA_OK;
    while (*limit && fgets(line, sizeof(line), file)) {
        number++;
        if (strstr(line, pattern)) {
            char row[4608];
            int n = snprintf(row, sizeof(row), "%s:%u:%s", path, number, line);
            if (n >= 0 && (size_t)n >= sizeof(row))
                n = (int)sizeof(row) - 1;
            if (n > 0 && append_out(io, row, (uint32_t)n) != MA_OK) break;
            (*limit)--;
        }
    }
    fclose(file);
    return MA_OK;
}

static ma_status search_text(void *user, const uint8_t *args, uint32_t len,
                             ma_tool_io *io)
{
    char pattern[256], path[512], full[1080];
    uint32_t limit;
    struct stat sb;
    DIR *dir;
    struct dirent *de;
    (void)user;
    if (ma_tool_args_string(args, len, "pattern", true,
                            pattern, sizeof(pattern)) != MA_OK ||
        ma_tool_args_string(args, len, "path", true,
                            path, sizeof(path)) != MA_OK ||
        ma_tool_args_u32(args, len, "limit", false, 100, &limit) != MA_OK)
        return MA_ERR_INVAL;
    if (stat(path, &sb) != 0) return MA_ERR_TOOL;
    if (!S_ISDIR(sb.st_mode)) return search_file(path, pattern, &limit, io);
    dir = opendir(path);
    if (!dir) return MA_ERR_TOOL;
    while (limit && (de = readdir(dir)) != NULL) {
        int n;
        if (de->d_name[0] == '.') continue;
        n = snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(full)) continue;
        if (stat(full, &sb) == 0 && S_ISREG(sb.st_mode))
            (void)search_file(full, pattern, &limit, io);
    }
    closedir(dir);
    return MA_OK;
}

uint32_t ma_linux_tools_init(ma_linux_tools *host)
{
    if (!host) return 0;
    memset(host, 0, sizeof(*host));
    host->bash.pipe_fd = -1;
    host->defs[0] = (ma_tool_def){
        "bash",
        "Run a non-interactive Bash command. Returns bounded merged stdout/stderr, "
        "exit code, timeout and truncation metadata.",
        bash_schema, bash_start, bash_validate, bash_poll, bash_cancel, host
    };
    host->defs[1] = (ma_tool_def){
        "read_file",
        "Read a text file using one-based line offset and limit.",
        read_schema, read_file, read_validate, NULL, NULL, host
    };
    host->defs[2] = (ma_tool_def){
        "list_dir",
        "List immediate directory entries without reading file contents.",
        list_schema, list_dir, list_validate, NULL, NULL, host
    };
    host->defs[3] = (ma_tool_def){
        "search_text",
        "Literal text search in one file or immediate files in a directory.",
        search_schema, search_text, search_validate, NULL, NULL, host
    };
    return 4;
}
