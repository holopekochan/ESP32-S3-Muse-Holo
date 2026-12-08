// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void goouuu_camera_register(void);
bool goouuu_camera_capture_b64(char **jpeg_base64, const char **error);

#ifdef __cplusplus
}
#endif
