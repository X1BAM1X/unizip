/* SPDX-License-Identifier: MIT */

#ifndef UZ_DETECT_H
#define UZ_DETECT_H

#include <stddef.h>
#include "unizip.h"

int uz_is_tar_header(const unsigned char *buf, size_t len);
uz_format_t uz_detect_format(const char *path, uz_archive_t *out);

#endif
