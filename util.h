/* SPDX-License-Identifier: MIT */

#ifndef UZ_UTIL_H
#define UZ_UTIL_H

#include <stddef.h>

int uz_command_exists(const char *cmd);
const char *uz_pick_command(const char *const *candidates);

int uz_run(char *const argv[]);
int uz_run_quiet(char *const argv[]);
int uz_run_discard_stdout(char *const argv[], int quiet);
int uz_run_capture_head(char *const argv[], unsigned char *buf, size_t cap);
#define UZ_PTY_UNAVAILABLE (-2)
int uz_run_pty(char *const argv[], const char *password, int quiet);
int uz_run_pipeline(char *const argv1[], char *const argv2[],
                    int quiet, int discard_second_stdout);
int uz_run_to_file(char *const argv[], const char *outfile,
                   const char *srcpath, int quiet);

int uz_mkdir_p(const char *path);
int uz_file_exists(const char *path);
int uz_ends_with(const char *text, const char *suffix);
int uz_ends_with_ci(const char *text, const char *suffix);
int uz_same_file(const char *a, const char *b);

const char *uz_basename(const char *path);
char *uz_path_join(const char *dir, const char *name);

#endif
