// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for the C library's <string.h>, which a bare-metal target does not provide.
#pragma once
#include <stddef.h>
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
