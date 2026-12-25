// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for Zephyr's <zephyr/bluetooth/crypto.h>, for the tests on a development machine: it is not Zephyr.
#ifndef STANDIN_CRYPTO_H
#define STANDIN_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

int bt_rand(void *buf, size_t len);

// For the tests: what bt_rand returns. With 0, it writes random bytes. With an error, it writes the first half of
// them and returns the error, once `standin_rand_good` more calls have worked.
extern int standin_rand;
extern unsigned standin_rand_good;
extern const uint8_t *standin_rand_at; // the buffer of the latest call
extern size_t standin_rand_asked;      // the bytes requested, by every call since the test set it to 0

#endif
