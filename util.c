/* SPDX-License-Identifier: MIT */

#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include <sys/wait.h>
#include <sys/stat.h>

#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <termios.h>
#include <time.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <unistd.h>

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

int uz_command_exists(const char *cmd)
{
    const char *path_env = getenv("PATH");
    if (!path_env) {
        return 0;
    }

    char *path_copy = strdup(path_env);
    if (!path_copy) {
        return 0;
    }

    char *saveptr;
    char *dir = strtok_r(path_copy, ":", &saveptr);
    while (dir) {
        size_t dir_len = strlen(dir);
        if (dir_len > 0 && dir[dir_len - 1] == '/') {
            dir_len--;
        }
        if (dir_len == 0) {
            dir = strtok_r(NULL, ":", &saveptr);
            continue;
        }

        size_t need = dir_len + 1 + strlen(cmd) + 1;
        char *path = malloc(need);
        if (!path) {
            free(path_copy);
            return 0;
        }
        snprintf(path, need, "%.*s/%s", (int)dir_len, dir, cmd);

        int found = access(path, X_OK) == 0;
        free(path);
        if (found) {
            free(path_copy);
            return 1;
        }
        dir = strtok_r(NULL, ":", &saveptr);
    }

    free(path_copy);
    return 0;
}

const char *uz_pick_command(const char *const *candidates)
{
    for (int i = 0; candidates[i]; i++) {
        if (uz_command_exists(candidates[i])) {
            return candidates[i];
        }
    }
    return NULL;
}

static void redirect_stdin_devnull(void);

static int status_code(int status)
{
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 125;
}

static int wait_child(int pid)
{
    int status;

    if (waitpid(pid, &status, 0) < 0) {
        return 125;
    }
    return status_code(status);
}

int uz_run_pipeline(char *const argv1[], char *const argv2[],
                    int quiet, int discard_second_stdout)
{
    if (!uz_command_exists(argv1[0])) {
        fprintf(stderr, "uz: required command not found: %s\n", argv1[0]);
        return 127;
    }
    if (!uz_command_exists(argv2[0])) {
        fprintf(stderr, "uz: required command not found: %s\n", argv2[0]);
        return 127;
    }

    int pipefd[2];
    if (pipe(pipefd) == -1) {
        return 126;
    }

    int pid1 = fork();
    if (pid1 == 0) {
        redirect_stdin_devnull();
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        if (quiet) {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
        }
        execvp(argv1[0], argv1);
        _exit(127);
    }
    if (pid1 < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 126;
    }

    int pid2 = fork();
    if (pid2 == 0) {
        close(pipefd[1]);
        dup2(pipefd[0], STDIN_FILENO);
        close(pipefd[0]);
        if (quiet || discard_second_stdout) {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                if (discard_second_stdout) {
                    dup2(devnull, STDOUT_FILENO);
                }
                if (quiet) {
                    dup2(devnull, STDOUT_FILENO);
                    dup2(devnull, STDERR_FILENO);
                }
                close(devnull);
            }
        }
        execvp(argv2[0], argv2);
        _exit(127);
    }
    if (pid2 < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        waitpid(pid1, NULL, 0);
        return 126;
    }

    close(pipefd[0]);
    close(pipefd[1]);

    int status1;
    int status2;
    waitpid(pid1, &status1, 0);
    waitpid(pid2, &status2, 0);

    int rc2 = status_code(status2);
    if (rc2 != 0) {
        return rc2;
    }
    return status_code(status1);
}

/* uz never supports interactive child commands; do not let them wait on a tty. */
static void redirect_stdin_devnull(void)
{
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        close(devnull);
    }
}

int uz_run(char *const argv[])
{
    int pid = fork();
    if (pid == 0) {
        redirect_stdin_devnull();
        execvp(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) {
        return 126;
    }
    return wait_child(pid);
}

int uz_run_quiet(char *const argv[])
{
    int pid = fork();
    if (pid == 0) {
        redirect_stdin_devnull();
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull < 0) {
            _exit(127);
        }
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        close(devnull);
        execvp(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) {
        return 126;
    }
    return wait_child(pid);
}

int uz_run_discard_stdout(char *const argv[], int quiet)
{
    int pid = fork();
    if (pid == 0) {
        redirect_stdin_devnull();
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull < 0) {
            _exit(127);
        }
        dup2(devnull, STDOUT_FILENO);
        if (quiet) {
            dup2(devnull, STDERR_FILENO);
        }
        close(devnull);
        execvp(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) {
        return 126;
    }
    return wait_child(pid);
}

int uz_run_capture_head(char *const argv[], unsigned char *buf, size_t cap)
{
    int pipefd[2];
    if (pipe(pipefd) == -1) {
        return 0;
    }

    int pid = fork();
    if (pid == 0) {
        redirect_stdin_devnull();
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }

    close(pipefd[1]);
    size_t total = 0;
    while (total < cap) {
        ssize_t n = read(pipefd[0], buf + total, cap - total);
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        total += (size_t)n;
    }
    close(pipefd[0]);
    waitpid(pid, NULL, 0);
    return (int)total;
}

static int contains_ci(const char *haystack, const char *needle)
{
    size_t n = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        if (strncasecmp(p, needle, n) == 0) {
            return 1;
        }
    }
    return 0;
}

static size_t trim_line_end(char *line)
{
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    return len;
}

static int line_is_password_prompt(char *line)
{
    size_t len = trim_line_end(line);
    if (len == 0 || line[len - 1] != ':') {
        return 0;
    }
    if (!contains_ci(line, "password")) {
        return 0;
    }
    if (contains_ci(line, "will not be") || contains_ci(line, "enter password") ||
        contains_ci(line, "password incorrect") || contains_ci(line, "reenter")) {
        return 1;
    }

    size_t start = len - 1;
    while (start > 0 && line[start - 1] != ' ' && line[start - 1] != '\t') {
        start--;
    }
    return len - 1 - start == 8 &&
           strncasecmp(line + start, "password", 8) == 0;
}

static int line_is_current_password_prompt(char *line)
{
    size_t len = trim_line_end(line);
    if (!contains_ci(line, "use current password")) {
        return 0;
    }
    return len >= 2 && strncasecmp(line + len - 2, "ll", 2) == 0;
}

static void write_all_fd(int fd, const char *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (w == 0) {
            break;
        }
        off += (size_t)w;
    }
}

int uz_run_pty(char *const argv[], const char *password, int quiet)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) {
        return UZ_PTY_UNAVAILABLE;
    }
    if (grantpt(master) != 0 || unlockpt(master) != 0) {
        close(master);
        return UZ_PTY_UNAVAILABLE;
    }
    char *sname = ptsname(master);
    if (!sname) {
        close(master);
        return UZ_PTY_UNAVAILABLE;
    }
    int slave = open(sname, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        close(master);
        return UZ_PTY_UNAVAILABLE;
    }

    struct termios tio;
    if (tcgetattr(slave, &tio) == 0) {
        tio.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ISIG);
        tio.c_oflag &= (tcflag_t)~OPOST;
        tcsetattr(slave, TCSANOW, &tio);
    }

    int pid = fork();
    if (pid == 0) {
        setsid();
        (void)ioctl(slave, TIOCSCTTY, 0);
        dup2(slave, STDIN_FILENO);
        dup2(slave, STDOUT_FILENO);
        dup2(slave, STDERR_FILENO);
        if (slave > 2) {
            close(slave);
        }
        close(master);
#ifdef __linux__
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() == 1) {
            _exit(127);
        }
#endif
        execvp(argv[0], argv);
        _exit(127);
    }

    close(slave);
    if (pid < 0) {
        close(master);
        return 126;
    }

    char line[512];
    size_t line_len = 0;
    int password_sent = 0;
    line[0] = '\0';
    char buf[4096];

    for (;;) {
        ssize_t n = read(master, buf, sizeof(buf));
        if (n > 0) {
            if (!quiet) {
                write_all_fd(STDOUT_FILENO, buf, (size_t)n);
            }

            for (ssize_t k = 0; k < n; k++) {
                char c = buf[k];
                if (c == '\n' || c == '\r') {
                    line_len = 0;
                    line[0] = '\0';
                } else if (line_len < sizeof(line) - 1) {
                    line[line_len++] = c;
                    line[line_len] = '\0';
                } else {
                    memmove(line, line + 1, sizeof(line) - 2);
                    line_len = sizeof(line) - 2;
                    line[line_len++] = c;
                    line[line_len] = '\0';
                }
            }

            if (password && *password) {
                int reply_kind = 0;
                if (line_is_current_password_prompt(line)) {
                    reply_kind = 1;
                } else if (line_is_password_prompt(line)) {
                    reply_kind = 2;
                }
                if (reply_kind) {
                    if (reply_kind == 2 && password_sent) {
                        kill(pid, SIGTERM);
                        break;
                    }
                    struct timespec ts = { 0, 50 * 1000 * 1000 };
                    nanosleep(&ts, NULL);
                    if (reply_kind == 1) {
                        write_all_fd(master, "A\n", 2);
                    } else {
                        password_sent = 1;
                        write_all_fd(master, password, strlen(password));
                        write_all_fd(master, "\n", 1);
                    }
                    line_len = 0;
                    line[0] = '\0';
                }
            }
        } else if (n == 0) {
            break;
        } else {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
    }
    close(master);
    return wait_child(pid);
}

static int ensure_dir(const char *path)
{
    if (mkdir(path, 0755) == 0) {
        return 0;
    }
    if (errno == EEXIST) {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            return 0;
        }
        errno = ENOTDIR;
    }
    return -1;
}

int uz_mkdir_p(const char *path)
{
    char *tmp;
    char *p = NULL;
    size_t len;
    int rc = 0;

    if (!path || !*path) {
        return -1;
    }

    tmp = strdup(path);
    if (!tmp) {
        return -1;
    }

    len = strlen(tmp);
    if (len > 1 && tmp[len - 1] == '/') {
        tmp[len - 1] = '\0';
    }

    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (ensure_dir(tmp) != 0) {
                rc = -1;
                goto done;
            }
            *p = '/';
        }
    }

    if (ensure_dir(tmp) != 0) {
        rc = -1;
    }

done:
    free(tmp);
    return rc;
}

int uz_file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

int uz_ends_with(const char *text, const char *suffix)
{
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);

    if (suffix_len > text_len) {
        return 0;
    }

    return strcmp(text + text_len - suffix_len, suffix) == 0;
}

int uz_ends_with_ci(const char *text, const char *suffix)
{
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);

    if (suffix_len > text_len) {
        return 0;
    }

    return strcasecmp(text + text_len - suffix_len, suffix) == 0;
}

int uz_same_file(const char *a, const char *b)
{
    struct stat sa;
    struct stat sb;

    if (stat(a, &sa) != 0 || stat(b, &sb) != 0) {
        return 0;
    }
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

const char *uz_basename(const char *path)
{
    if (!path) {
        return "";
    }
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

char *uz_path_join(const char *dir, const char *name)
{
    if (!dir || !name) {
        return NULL;
    }

    size_t dir_len = strlen(dir);
    size_t name_len = strlen(name);
    size_t sep = (dir_len > 0 && dir[dir_len - 1] == '/') ? 0 : 1;
    char *result = malloc(dir_len + sep + name_len + 1);
    if (!result) {
        return NULL;
    }

    memcpy(result, dir, dir_len);
    if (sep) {
        result[dir_len] = '/';
    }
    memcpy(result + dir_len + sep, name, name_len + 1);
    return result;
}

int uz_run_to_file(char *const argv[], const char *outfile,
                   const char *srcpath, int quiet)
{
    struct stat st;
    mode_t mode = 0644;

    if (lstat(outfile, &st) == 0 && S_ISLNK(st.st_mode)) {
        fprintf(stderr, "uz: refusing to overwrite symlink: %s\n", outfile);
        return ELOOP;
    }

    if (srcpath && stat(srcpath, &st) == 0) {
        mode = st.st_mode & 0777;
    }

    const char *slash = strrchr(outfile, '/');
    size_t dlen = slash ? (size_t)(slash - outfile + 1) : 0;
    const char *tmpl = ".uz.tmp.XXXXXX";
    size_t tlen = strlen(tmpl);
    char *tmpfile = malloc(dlen + tlen + 1);
    if (!tmpfile) {
        fprintf(stderr, "uz: out of memory\n");
        return 126;
    }
    if (dlen) {
        memcpy(tmpfile, outfile, dlen);
    }
    memcpy(tmpfile + dlen, tmpl, tlen + 1);

    int fd = mkstemp(tmpfile);
    if (fd < 0) {
        int err = errno;
        errno = err;
        perror(outfile);
        free(tmpfile);
        return err;
    }
    (void)fchmod(fd, mode);
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    int pipe_to_file[2];
    if (pipe(pipe_to_file) == -1) {
        int err = errno;
        perror("pipe");
        close(fd);
        unlink(tmpfile);
        free(tmpfile);
        return err;
    }

    int pid = fork();
    if (pid == 0) {
        redirect_stdin_devnull();
        close(pipe_to_file[0]);
        dup2(pipe_to_file[1], STDOUT_FILENO);
        close(pipe_to_file[1]);
        if (quiet) {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    if (pid < 0) {
        close(pipe_to_file[0]);
        close(pipe_to_file[1]);
        close(fd);
        unlink(tmpfile);
        free(tmpfile);
        return 126;
    }

    close(pipe_to_file[1]);

    ssize_t n;
    char buf[8192];
    int io_failed = 0;

    for (;;) {
        n = read(pipe_to_file[0], buf, sizeof(buf));
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            io_failed = 1;
            break;
        }

        ssize_t off = 0;
        while (off < n) {
            ssize_t written = write(fd, buf + off, (size_t)(n - off));
            if (written <= 0) {
                if (written < 0 && errno == EINTR) {
                    continue;
                }
                io_failed = 1;
                break;
            }
            off += written;
        }
        if (io_failed) {
            break;
        }
    }

    close(pipe_to_file[0]);
    close(fd);

    int status;
    waitpid(pid, &status, 0);

    int result;
    if (io_failed) {
        result = 126;
    } else if (WIFEXITED(status)) {
        result = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result = 128 + WTERMSIG(status);
    } else {
        result = 125;
    }

    if (result == 0) {
        if (rename(tmpfile, outfile) != 0) {
            int err = errno;
            errno = err;
            perror(outfile);
            unlink(tmpfile);
            result = err;
        }
    } else {
        unlink(tmpfile);
    }

    free(tmpfile);
    return result;
}
