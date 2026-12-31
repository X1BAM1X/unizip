/* SPDX-License-Identifier: MIT */

#define _POSIX_C_SOURCE 200809L

#include "extract.h"
#include "detect.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int trace_commands = 0;

static void trace_command(char *const argv[])
{
    int mask_next = 0;

    if (!trace_commands) {
        return;
    }

    fputs("uz: exec:", stderr);
    for (int i = 0; argv[i]; i++) {
        const char *p = argv[i];
        int secret = mask_next;

        mask_next = 0;
        if (!secret) {
            if (strcmp(p, "-P") == 0 || strcmp(p, "-p") == 0) {
                mask_next = 1;
            } else if (strncmp(p, "-p", 2) == 0 && p[2] != '\0' &&
                       strcmp(p, "-p-") != 0) {
                secret = 1;
            }
        }

        if (secret) {
            fputs(" '***'", stderr);
            continue;
        }

        fputs(" '", stderr);
        for (; *p; p++) {
            if (*p == '\'') {
                fputs("'\\''", stderr);
            } else {
                fputc(*p, stderr);
            }
        }
        fputc('\'', stderr);
    }
    fputc('\n', stderr);
}

static const char *seven_zip(void)
{
    static const char *const candidates[] = { "7z", "7za", "7zz", NULL };
    return uz_pick_command(candidates);
}

/* unrar-free shares the name but is not fully command-line compatible. */
static int unrar_is_free(void)
{
    static int cached = -1;

    if (cached >= 0) {
        return cached;
    }

    cached = 0;
    FILE *fp = popen("unrar 2>&1", "r");
    if (fp) {
        char buf[512];
        size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
        buf[n] = '\0';
        pclose(fp);
        if (strstr(buf, "unrar-free")) {
            cached = 1;
        }
    }
    return cached;
}

static int run(char *const argv[], int quiet)
{
    trace_command(argv);
    if (!uz_command_exists(argv[0])) {
        fprintf(stderr, "uz: required command not found: %s\n", argv[0]);
        return 127;
    }
    return quiet ? uz_run_quiet(argv) : uz_run(argv);
}

/* Discard stdout, keep stderr unless quiet. */
static int run_discard_stdout(char *const argv[], int quiet)
{
    trace_command(argv);
    if (!uz_command_exists(argv[0])) {
        fprintf(stderr, "uz: required command not found: %s\n", argv[0]);
        return 127;
    }
    return uz_run_discard_stdout(argv, quiet);
}

static int tar_is_gnu(void)
{
    static int cached = -1;

    if (cached >= 0) {
        return cached;
    }

    cached = 0;
    FILE *fp = popen("tar --version 2>&1", "r");
    if (fp) {
        char buf[256];
        size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
        buf[n] = '\0';
        pclose(fp);
        if (strstr(buf, "GNU tar")) {
            cached = 1;
        }
    }
    return cached;
}

static int run_password_fallback(char *const argv[], int quiet,
                                 const char *password)
{
    char *args[16];
    char *pw_opt = NULL;
    int n = 0;
    int start = 1;

    args[n++] = argv[0];
    if (strcmp(argv[0], "unzip") == 0) {
        args[n++] = "-P";
        args[n++] = (char *)password;
    } else if (strcmp(argv[0], "unar") == 0 || strcmp(argv[0], "lsar") == 0) {
        args[n++] = "-p";
        args[n++] = (char *)password;
    } else if (strcmp(argv[0], "unrar") == 0 ||
               strcmp(argv[0], "7z") == 0 ||
               strcmp(argv[0], "7za") == 0 ||
               strcmp(argv[0], "7zz") == 0) {
        size_t len = strlen(password) + 3;
        pw_opt = malloc(len);
        if (!pw_opt) {
            return 126;
        }
        snprintf(pw_opt, len, "-p%s", password);
        if (argv[1]) {
            args[n++] = argv[1];
            start = 2;
        }
        args[n++] = pw_opt;
    } else {
        return 126;
    }

    for (int i = start; argv[i]; i++) {
        args[n++] = argv[i];
    }
    args[n] = NULL;

    trace_command(args);
    int rc;
    if (!uz_command_exists(args[0])) {
        fprintf(stderr, "uz: required command not found: %s\n", args[0]);
        rc = 127;
    } else {
        rc = quiet ? uz_run_quiet(args) : uz_run(args);
    }
    free(pw_opt);
    return rc;
}

static int run_with_password(char *const argv[], int quiet,
                             const char *password)
{
    trace_command(argv);
    if (!uz_command_exists(argv[0])) {
        fprintf(stderr, "uz: required command not found: %s\n", argv[0]);
        return 127;
    }
    if (password && *password) {
        int rc = uz_run_pty(argv, password, quiet);
        if (rc == UZ_PTY_UNAVAILABLE) {
            fprintf(stderr,
                    "uz: warning: pseudo-terminal unavailable; "
                    "passing password on the command line\n");
            return run_password_fallback(argv, quiet, password);
        }
        return rc;
    }
    return quiet ? uz_run_quiet(argv) : uz_run(argv);
}

static int is_empty_zip(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return 0;
    }
    unsigned char hdr[4];
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);
    return n == sizeof(hdr) && memcmp(hdr, "PK\x05\x06", 4) == 0;
}

/*
 * Info-ZIP treats the archive name as a wildcard pattern. Pass a file
 * descriptor path instead when the name contains glob characters.
 */
static char *zip_safe_path(const char *path, int *fd_out)
{
    *fd_out = -1;

    if (strpbrk(path, "*?[") == NULL) {
        return strdup(path);
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return NULL;
    }

    char buf[64];
    snprintf(buf, sizeof(buf), "/proc/self/fd/%d", fd);
    char *result = strdup(buf);
    if (!result) {
        close(fd);
        return NULL;
    }
    *fd_out = fd;
    return result;
}

static int handle_zip(const char *path, const char *dest, int force,
                      int quiet, const char *password)
{
    char *argv[10];
    int i = 0;

    if (is_empty_zip(path)) {
        return 0;
    }

    int zipfd = -1;
    char *zpath = zip_safe_path(path, &zipfd);
    if (!zpath) {
        perror(path);
        return errno ? errno : 1;
    }

    argv[i++] = "unzip";
    argv[i++] = force ? "-o" : "-n";
    if (!(password && *password)) {
        argv[i++] = "-P";
        argv[i++] = "";
    }
    argv[i++] = zpath;
    argv[i++] = "-d";
    argv[i++] = (char *)dest;

    argv[i] = NULL;
    int rc = run_with_password(argv, quiet, password);
    if (zipfd >= 0) {
        close(zipfd);
    }
    free(zpath);
    return rc;
}

static int handle_7z(const char *path, const char *dest, int force,
                     int quiet, const char *password)
{
    char *argv[10];
    char *out_opt = NULL;
    int i = 0;
    int rc;
    const char *tool = seven_zip();

    if (!tool) {
        fprintf(stderr, "uz: required command not found: 7z\n");
        return 127;
    }

    argv[i++] = (char *)tool;
    argv[i++] = "x";
    argv[i++] = "-y";
    argv[i++] = force ? "-aoa" : "-aos";
    argv[i++] = (char *)path;

    size_t out_len = strlen(dest) + 3;
    out_opt = malloc(out_len);
    if (!out_opt) {
        fprintf(stderr, "uz: out of memory\n");
        return 126;
    }
    snprintf(out_opt, out_len, "-o%s", dest);
    argv[i++] = out_opt;
    argv[i] = NULL;

    rc = run_with_password(argv, quiet, password);
    free(out_opt);
    return rc;
}

static int handle_rar(const char *path, const char *dest, int force,
                      int quiet, const char *password)
{
    char *argv[10];
    int i = 0;

    if (uz_command_exists("unrar") && !unrar_is_free()) {
        argv[i++] = "unrar";
        argv[i++] = "x";
        argv[i++] = force ? "-o+" : "-o-";
        argv[i++] = (char *)path;
        argv[i++] = (char *)dest;

        if (!(password && *password)) {
            argv[i++] = "-p-";
        }

        argv[i] = NULL;
        return run_with_password(argv, quiet, password);
    }

    if (uz_command_exists("unar")) {
        argv[i++] = "unar";
        argv[i++] = "-o";
        argv[i++] = (char *)dest;
        argv[i++] = force ? "-f" : "-s";
        if (!(password && *password)) {
            argv[i++] = "-p";
            argv[i++] = "";
        }
        argv[i++] = (char *)path;
        argv[i] = NULL;
        return run_with_password(argv, quiet, password);
    }

    if (seven_zip()) {
        return handle_7z(path, dest, force, quiet, password);
    }

    fprintf(stderr, "uz: rar extraction needs unrar, unar or 7z\n");
    return 127;
}

static const char *decompress_tool(uz_format_t fmt)
{
    switch (fmt) {
    case UZ_FORMAT_GZIP:
    case UZ_FORMAT_COMPRESS:
        return "gzip";
    case UZ_FORMAT_BZIP2:
        return "bzip2";
    case UZ_FORMAT_XZ:
    case UZ_FORMAT_LZMA:
        return "xz";
    case UZ_FORMAT_ZSTD:
        return "zstd";
    case UZ_FORMAT_LZ4:
        return "lz4";
    case UZ_FORMAT_LZIP:
        return "lzip";
    default:
        return NULL;
    }
}

static int run_pipeline(char *const argv1[], char *const argv2[],
                        int quiet, int discard_second_stdout)
{
    trace_command(argv1);
    trace_command(argv2);
    return uz_run_pipeline(argv1, argv2, quiet, discard_second_stdout);
}

static int handle_tar(const char *path, const char *dest, int quiet,
                      uz_format_t fmt, int force)
{
    int gnu = tar_is_gnu();

    if (fmt == UZ_FORMAT_TAR) {
        char *argv[12];
        int i = 0;
        argv[i++] = "tar";
        if (gnu) {
            argv[i++] = "--force-local";
        }
        argv[i++] = "-xf";
        argv[i++] = (char *)path;
        argv[i++] = "-C";
        argv[i++] = (char *)dest;
        if (!force && gnu) {
            argv[i++] = "--skip-old-files";
        }
        argv[i] = NULL;
        return run(argv, quiet);
    }

    const char *tool = decompress_tool(fmt);
    if (!tool) {
        fprintf(stderr, "uz: unsupported tar stream format\n");
        return 1;
    }

    char *dec_argv[4];
    int di = 0;
    dec_argv[di++] = (char *)tool;
    dec_argv[di++] = "-dc";
    dec_argv[di++] = (char *)path;
    dec_argv[di] = NULL;

    char *tar_argv[10];
    int ti = 0;
    tar_argv[ti++] = "tar";
    tar_argv[ti++] = "-xf";
    tar_argv[ti++] = "-";
    tar_argv[ti++] = "-C";
    tar_argv[ti++] = (char *)dest;
    if (!force && gnu) {
        tar_argv[ti++] = "--skip-old-files";
    }
    tar_argv[ti] = NULL;

    return run_pipeline(dec_argv, tar_argv, quiet, 0);
}

static int list_tar_stream(uz_format_t fmt, const char *path, int quiet,
                           int discard_stdout)
{
    const char *tool = decompress_tool(fmt);
    if (!tool) {
        fprintf(stderr, "uz: unsupported tar stream format\n");
        return 1;
    }

    char *dec_argv[4];
    int di = 0;
    dec_argv[di++] = (char *)tool;
    dec_argv[di++] = "-dc";
    dec_argv[di++] = (char *)path;
    dec_argv[di] = NULL;

    char *tar_argv[4];
    int ti = 0;
    tar_argv[ti++] = "tar";
    tar_argv[ti++] = "-tf";
    tar_argv[ti++] = "-";
    tar_argv[ti] = NULL;

    return run_pipeline(dec_argv, tar_argv, quiet, discard_stdout);
}

/* Build the output path for a single-file compressed stream. */
static char *stream_out_path(const char *path, const char *dest)
{
    char *base = strdup(path);
    char *name;
    char *dot;
    char *out;

    if (!base) {
        return NULL;
    }

    name = (char *)uz_basename(base);
    dot = strrchr(name, '.');
    if (dot && dot != name) {
        *dot = '\0';
    }

    out = (strcmp(dest, ".") == 0) ? strdup(name) : uz_path_join(dest, name);
    free(base);
    if (!out) {
        return NULL;
    }

    if (strcmp(out, path) == 0 || uz_same_file(out, path)) {
        char *alt = NULL;
        for (int n = 0; n < 100; n++) {
            size_t need = strlen(out) + 24;
            alt = malloc(need);
            if (!alt) {
                free(out);
                return NULL;
            }
            if (n == 0) {
                snprintf(alt, need, "%s.out", out);
            } else {
                snprintf(alt, need, "%s.out.%d", out, n);
            }
            if (!uz_file_exists(alt)) {
                break;
            }
            free(alt);
            alt = NULL;
        }
        if (!alt) {
            free(out);
            return NULL;
        }
        free(out);
        out = alt;
    }

    return out;
}

static int run_stream(char *const argv[], const char *path, const char *dest,
                      int force, int quiet)
{
    char *outfile;
    int rc;

    trace_command(argv);
    if (!uz_command_exists(argv[0])) {
        fprintf(stderr, "uz: required command not found: %s\n", argv[0]);
        return 127;
    }

    outfile = stream_out_path(path, dest);
    if (!outfile) {
        fprintf(stderr, "uz: out of memory\n");
        return 126;
    }

    if (!force && uz_file_exists(outfile)) {
        fprintf(stderr, "uz: %s already exists, skipping (use -f to overwrite)\n",
                outfile);
        free(outfile);
        return 0;
    }

    rc = uz_run_to_file(argv, outfile, path, quiet);
    free(outfile);
    return rc;
}

static int handle_gzip(const char *path, const char *dest, int quiet,
                       const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "gzip";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int handle_bzip2(const char *path, const char *dest, int quiet,
                        const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "bzip2";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int handle_xz(const char *path, const char *dest, int quiet,
                     const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "xz";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int handle_zstd(const char *path, const char *dest, int quiet,
                       const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "zstd";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int handle_lz4(const char *path, const char *dest, int quiet,
                      const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "lz4";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int handle_compress(const char *path, const char *dest, int quiet,
                           const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "gzip";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int handle_lzip(const char *path, const char *dest, int quiet,
                       const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "lzip";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int handle_lzma(const char *path, const char *dest, int quiet,
                       const char *password, int force)
{
    (void)password;
    char *argv[4];
    int i = 0;

    argv[i++] = "xz";
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_stream(argv, path, dest, force, quiet);
}

static int list_archive(const uz_archive_t *arc, const char *path,
                        const char *dest, const char *password)
{
    char *argv[10];
    int i = 0;
    int rc;
    int zipfd = -1;
    char *zpath;
    const char *tool;

    switch (arc->format) {
    case UZ_FORMAT_ZIP:
        if (is_split_archive(path)) {
            break;
        }
        if (is_empty_zip(path)) {
            return 0;
        }
        zpath = zip_safe_path(path, &zipfd);
        if (!zpath) {
            perror(path);
            return errno ? errno : 1;
        }
        argv[i++] = "unzip";
        argv[i++] = "-l";
        if (!(password && *password)) {
            argv[i++] = "-P";
            argv[i++] = "";
        }
        argv[i++] = zpath;
        argv[i] = NULL;
        rc = run_with_password(argv, 0, password);
        if (zipfd >= 0) {
            close(zipfd);
        }
        free(zpath);
        return rc;

    case UZ_FORMAT_RAR:
        if (is_split_archive(path)) {
            break;
        }
        if (uz_command_exists("unrar") && !unrar_is_free()) {
            argv[i++] = "unrar";
            argv[i++] = "l";
            if (!(password && *password)) {
                argv[i++] = "-p-";
            }
            argv[i++] = (char *)path;
            argv[i] = NULL;
            return run_with_password(argv, 0, password);
        }
        if (uz_command_exists("lsar")) {
            argv[i++] = "lsar";
            if (!(password && *password)) {
                argv[i++] = "-p";
                argv[i++] = "";
            }
            argv[i++] = (char *)path;
            argv[i] = NULL;
            return run_with_password(argv, 0, password);
        }
        break;

    case UZ_FORMAT_7Z:
        break;

    case UZ_FORMAT_TAR:
        argv[i++] = "tar";
        if (tar_is_gnu()) {
            argv[i++] = "--force-local";
        }
        argv[i++] = "-tf";
        argv[i++] = (char *)path;
        argv[i] = NULL;
        return run(argv, 0);

    default:
        if (arc->is_tar_wrapped) {
            return list_tar_stream(arc->format, path, 0, 0);
        }
        if (arc->format == UZ_FORMAT_UNKNOWN) {
            break;
        }
        {
            char *outfile = stream_out_path(path, dest);
            if (!outfile) {
                fprintf(stderr, "uz: out of memory\n");
                return 126;
            }
            printf("%s\n", outfile);
            free(outfile);
            return 0;
        }
    }

    tool = seven_zip();
    if (!tool) {
        fprintf(stderr, "uz: required command not found: 7z\n");
        return 127;
    }
    argv[i++] = (char *)tool;
    argv[i++] = "l";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_with_password(argv, 0, password);
}

static int test_stream(const char *path, uz_format_t fmt, int quiet)
{
    char *argv[4];
    int i = 0;
    const char *tool = decompress_tool(fmt);
    if (!tool) {
        return -1;
    }

    argv[i++] = (char *)tool;
    argv[i++] = "-t";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run(argv, quiet);
}

static int test_archive(const uz_archive_t *arc, const char *path,
                        int quiet, const char *password)
{
    char *argv[10];
    int i = 0;
    int rc;
    int zipfd = -1;
    char *zpath;
    const char *tool;

    switch (arc->format) {
    case UZ_FORMAT_ZIP:
        if (is_split_archive(path)) {
            break;
        }
        if (is_empty_zip(path)) {
            return 0;
        }
        zpath = zip_safe_path(path, &zipfd);
        if (!zpath) {
            perror(path);
            return errno ? errno : 1;
        }
        argv[i++] = "unzip";
        argv[i++] = "-t";
        if (!(password && *password)) {
            argv[i++] = "-P";
            argv[i++] = "";
        }
        argv[i++] = zpath;
        argv[i] = NULL;
        rc = run_with_password(argv, quiet, password);
        if (zipfd >= 0) {
            close(zipfd);
        }
        free(zpath);
        return rc;

    case UZ_FORMAT_RAR:
        if (is_split_archive(path)) {
            break;
        }
        if (uz_command_exists("unrar") && !unrar_is_free()) {
            argv[i++] = "unrar";
            argv[i++] = "t";
            argv[i++] = (char *)path;
            if (!(password && *password)) {
                argv[i++] = "-p-";
            }
            argv[i] = NULL;
            return run_with_password(argv, quiet, password);
        }
        if (uz_command_exists("lsar")) {
            argv[i++] = "lsar";
            argv[i++] = "-t";
            if (!(password && *password)) {
                argv[i++] = "-p";
                argv[i++] = "";
            }
            argv[i++] = (char *)path;
            argv[i] = NULL;
            return run_with_password(argv, quiet, password);
        }
        break;

    case UZ_FORMAT_7Z:
        break;

    case UZ_FORMAT_TAR:
        argv[i++] = "tar";
        if (tar_is_gnu()) {
            argv[i++] = "--force-local";
        }
        argv[i++] = "-tf";
        argv[i++] = (char *)path;
        argv[i] = NULL;
        return run_discard_stdout(argv, quiet);

    default:
        if (arc->is_tar_wrapped) {
            return list_tar_stream(arc->format, path, quiet, 1);
        }
        if (arc->format == UZ_FORMAT_UNKNOWN) {
            break;
        }
        return test_stream(path, arc->format, quiet);
    }

    tool = seven_zip();
    if (!tool) {
        fprintf(stderr, "uz: required command not found: 7z\n");
        return 127;
    }
    argv[i++] = (char *)tool;
    argv[i++] = "t";
    argv[i++] = (char *)path;
    argv[i] = NULL;
    return run_with_password(argv, quiet, password);
}

static char *path_dirname(const char *path)
{
    const char *slash = strrchr(path, '/');

    if (!slash) {
        return strdup(".");
    }
    if (slash == path) {
        return strdup("/");
    }

    size_t len = (size_t)(slash - path);
    char *dir = malloc(len + 1);
    if (!dir) {
        return NULL;
    }
    memcpy(dir, path, len);
    dir[len] = '\0';
    return dir;
}

static int strip_suffix(char *name, const char *suffix)
{
    size_t name_len = strlen(name);
    size_t suffix_len = strlen(suffix);

    if (name_len <= suffix_len ||
        strcasecmp(name + name_len - suffix_len, suffix) != 0) {
        return 0;
    }

    name[name_len - suffix_len] = '\0';
    return 1;
}

static int digits_only(const char *s, size_t n)
{
    if (n == 0) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return 0;
        }
    }
    return 1;
}

static void strip_volume_suffix(char *name)
{
    size_t len = strlen(name);

    if (len > 4 && name[len - 4] == '.') {
        if (digits_only(name + len - 3, 3) ||
            ((name[len - 3] == 'z' || name[len - 3] == 'Z' ||
              name[len - 3] == 'r' || name[len - 3] == 'R') &&
             digits_only(name + len - 2, 2))) {
            name[len - 4] = '\0';
            return;
        }
    }

    char *part = strrchr(name, '.');
    if (part && strncasecmp(part + 1, "part", 4) == 0 &&
        part[5] != '\0' && digits_only(part + 5, strlen(part + 5))) {
        *part = '\0';
    }
}

static void strip_archive_suffix(char *name)
{
    static const char *const suffixes[] = {
        ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.zstd",
        ".tar.lz4", ".tar.lz", ".tar.lzma", ".tar.Z",
        ".tgz", ".tbz", ".tbz2", ".txz", ".tzst", ".tlz4", ".tlz",
        ".tar",
        ".zip", ".rar", ".7z",
        ".gz", ".bz2", ".xz", ".zst", ".zstd", ".lz4", ".lz",
        ".lzma", ".Z",
        NULL
    };

    for (size_t i = 0; suffixes[i]; i++) {
        if (strip_suffix(name, suffixes[i])) {
            return;
        }
    }
}

static int is_bare_stream(uz_format_t fmt, int is_tar_wrapped)
{
    if (is_tar_wrapped) {
        return 0;
    }

    switch (fmt) {
    case UZ_FORMAT_GZIP:
    case UZ_FORMAT_BZIP2:
    case UZ_FORMAT_XZ:
    case UZ_FORMAT_ZSTD:
    case UZ_FORMAT_LZ4:
    case UZ_FORMAT_COMPRESS:
    case UZ_FORMAT_LZIP:
    case UZ_FORMAT_LZMA:
        return 1;
    default:
        return 0;
    }
}

char *uz_default_dest(const char *path, uz_format_t fmt, int is_tar_wrapped)
{
    char *dir = path_dirname(path);
    if (!dir) {
        return NULL;
    }

    /* A bare stream is written as a single file next to the archive. */
    if (is_bare_stream(fmt, is_tar_wrapped)) {
        return dir;
    }

    char *name = strdup(uz_basename(path));
    if (!name) {
        free(dir);
        return NULL;
    }

    strip_volume_suffix(name);
    strip_archive_suffix(name);
    strip_volume_suffix(name);
    if (!*name) {
        free(name);
        name = strdup("archive");
        if (!name) {
            free(dir);
            return NULL;
        }
    }

    char *dest;
    if (strcmp(dir, ".") == 0) {
        dest = strdup(name);
    } else {
        dest = uz_path_join(dir, name);
    }

    free(dir);
    free(name);
    if (!dest) {
        return NULL;
    }

    /* Avoid colliding with an archive that has no recognizable suffix. */
    if (strcmp(dest, path) == 0) {
        size_t need = strlen(dest) + 11;
        char *alt = malloc(need);
        if (!alt) {
            free(dest);
            return NULL;
        }
        snprintf(alt, need, "%s.extracted", dest);
        free(dest);
        dest = alt;
    }

    return dest;
}

int uz_probe_tar_stream(const uz_archive_t *arc, const char *path)
{
    if (!arc || arc->is_tar_wrapped) {
        return 0;
    }

    const char *tool = decompress_tool(arc->format);
    if (!tool) {
        return 0;
    }

    char *argv[4];
    int i = 0;
    argv[i++] = (char *)tool;
    argv[i++] = "-dc";
    argv[i++] = (char *)path;
    argv[i] = NULL;

    unsigned char hdr[512];
    int n = uz_run_capture_head(argv, hdr, sizeof(hdr));
    return n >= 512 && uz_is_tar_header(hdr, (size_t)n);
}

int uz_process(const uz_archive_t *arc, const char *path, const char *dest,
               int force, int quiet, int verbose, uz_mode_t mode,
               const char *password)
{
    if (!dest || !*dest) return -1;

    trace_commands = verbose;

    if (mode == UZ_MODE_LIST) {
        return list_archive(arc, path, dest, password);
    }
    if (mode == UZ_MODE_TEST) {
        return test_archive(arc, path, quiet, password);
    }

    int dest_existed = uz_file_exists(dest);
    if (uz_mkdir_p(dest) != 0) {
        perror(dest);
        return 1;
    }

    int rc;
    int split_container;
    switch (arc->format) {
    case UZ_FORMAT_ZIP:
    case UZ_FORMAT_RAR:
    case UZ_FORMAT_7Z:
    case UZ_FORMAT_TAR:
    case UZ_FORMAT_UNKNOWN:
        split_container = 1;
        break;
    default:
        split_container = 0;
        break;
    }

    if (is_split_archive(path) && split_container) {
        if (seven_zip()) {
            rc = handle_7z(path, dest, force, quiet, password);
        } else {
            fprintf(stderr, "uz: split archives require 7z\n");
            rc = 127;
        }
    } else if (arc->is_tar_wrapped) {
        rc = handle_tar(path, dest, quiet, arc->format, force);
    } else {
        switch (arc->format) {
            case UZ_FORMAT_ZIP:
                rc = handle_zip(path, dest, force, quiet, password);
                break;
            case UZ_FORMAT_RAR:
                rc = handle_rar(path, dest, force, quiet, password);
                break;
            case UZ_FORMAT_7Z:
                rc = handle_7z(path, dest, force, quiet, password);
                break;
            case UZ_FORMAT_TAR:
                rc = handle_tar(path, dest, quiet, UZ_FORMAT_TAR, force);
                break;
            case UZ_FORMAT_GZIP:
                rc = handle_gzip(path, dest, quiet, password, force);
                break;
            case UZ_FORMAT_BZIP2:
                rc = handle_bzip2(path, dest, quiet, password, force);
                break;
            case UZ_FORMAT_XZ:
                rc = handle_xz(path, dest, quiet, password, force);
                break;
            case UZ_FORMAT_ZSTD:
                rc = handle_zstd(path, dest, quiet, password, force);
                break;
            case UZ_FORMAT_LZ4:
                rc = handle_lz4(path, dest, quiet, password, force);
                break;
            case UZ_FORMAT_COMPRESS:
                rc = handle_compress(path, dest, quiet, password, force);
                break;
            case UZ_FORMAT_LZIP:
                rc = handle_lzip(path, dest, quiet, password, force);
                break;
            case UZ_FORMAT_LZMA:
                rc = handle_lzma(path, dest, quiet, password, force);
                break;
            default:
                rc = handle_7z(path, dest, force, quiet, password);
                break;
        }
    }

    if (rc != 0 && !dest_existed) {
        rmdir(dest);
    }
    return rc;
}

int is_split_archive(const char *path)
{
    const char *base = uz_basename(path);

    size_t len = strlen(base);
    if (len < 5) return 0;

    const char *suffix = base + len - 4;
    if (suffix[0] != '.') {
        return 0;
    }
    if (digits_only(suffix + 1, 3)) {
        return 1;
    }

    return 0;
}
