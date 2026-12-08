// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for Zephyr's <zephyr/bluetooth/crypto.h>, for the tests on a development machine: it is not Zephyr.
#ifndef STANDIN_CRYPTO_H
#define STANDIN_CRYPTO_H

#include <stddef.h>

int bt_rand(void *buf, size_t len);

// For the tests: what bt_rand returns. With 0, it writes random bytes; with an error, it writes nothing.
extern int standin_rand;

#endif
