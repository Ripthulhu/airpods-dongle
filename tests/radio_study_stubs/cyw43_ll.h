// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>
#define CYW43_BUS_MAX_BLOCK_SIZE 64u
typedef struct { int unused; } cyw43_ll_t;
int cyw43_ll_read_backplane_mem(cyw43_ll_t *,uint32_t,uint32_t,uint8_t *);
