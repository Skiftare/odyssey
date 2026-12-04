#pragma once

#include <stdint.h>

int mm_win32_error_to_errno(uint32_t);
int mm_winsock_error_to_errno(int);
