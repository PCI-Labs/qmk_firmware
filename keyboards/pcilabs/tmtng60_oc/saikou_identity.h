/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { SAIKOU_UID_SIZE = 12 };

bool saikou_read_uid(uint8_t uid[SAIKOU_UID_SIZE]);
bool saikou_identity_receive(const uint8_t *request, uint8_t length);
