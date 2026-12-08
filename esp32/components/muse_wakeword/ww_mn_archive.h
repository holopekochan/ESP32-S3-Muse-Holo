// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define WW_MN_VFS_ROOT "/holo-sr"
#define WW_MN_ARCHIVE_BYTES 2177224

bool ww_mn_archive_open(const char *path, const uint8_t expected_sha256[32]);
void ww_mn_archive_close(void);
