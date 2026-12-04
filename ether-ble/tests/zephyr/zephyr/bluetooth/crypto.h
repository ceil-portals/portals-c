// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stand-in for Zephyr's <zephyr/bluetooth/crypto.h>, for the tries on a desk computer: it is not Zephyr.
#ifndef STANDIN_CRYPTO_H
#define STANDIN_CRYPTO_H

#include <stddef.h>

int bt_rand(void *buf, size_t len);

// For the tries: what bt_rand answers. 0: it gives random bytes. An error: it gives nothing.
extern int standin_rand;

#endif
