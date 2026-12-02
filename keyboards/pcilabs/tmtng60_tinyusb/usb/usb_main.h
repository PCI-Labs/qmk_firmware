// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "gd32_usb.h"

bool usb_xinput_send(const xinput_report_t *report);
void usb_xinput_drain_output(void);
uint32_t usb_xinput_session(void);
