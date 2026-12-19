/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once

#include "ggml.h"
#include "ggml-backend.h"

#ifdef __cplusplus
extern "C" {
#endif

GGML_BACKEND_API ggml_backend_t ggml_backend_x1e_npu_init(void);
GGML_BACKEND_API bool ggml_backend_is_x1e_npu(ggml_backend_t backend);
GGML_BACKEND_API ggml_backend_reg_t ggml_backend_x1e_npu_reg(void);

#ifdef __cplusplus
}
#endif
