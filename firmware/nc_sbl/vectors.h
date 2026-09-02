/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 * See LICENSE.
 */

#ifndef NC_SBL_VECTORS_H
#define NC_SBL_VECTORS_H

#include <stdint.h>

void vectors_install(void);

void sbl_exception(uint32_t vec, uint32_t pc);

#endif
