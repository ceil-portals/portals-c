// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for Zephyr's <zephyr/kernel.h>, for the tests on a development machine: it is not Zephyr. It has what
// zephyr/ether-ble-zephyr.c uses, with the same interfaces as in Zephyr, and no threads.
#ifndef STANDIN_KERNEL_H
#define STANDIN_KERNEL_H

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  int64_t ticks; // here, milliseconds
} k_timeout_t;
#define K_NO_WAIT ((k_timeout_t){ 0 })
#define K_MSEC(ms) ((k_timeout_t){ (ms) })

struct k_msgq {
  char *buffer;
  size_t msg_size;
  uint32_t max_msgs, used_msgs, first;
};
#define K_MSGQ_DEFINE(q_name, q_msg_size, q_max_msgs, q_align) \
  static char q_name##_buffer[(q_max_msgs) * (q_msg_size)];   \
  struct k_msgq q_name = { q_name##_buffer, (q_msg_size), (q_max_msgs), 0, 0 }

int k_msgq_put(struct k_msgq *msgq, const void *data, k_timeout_t timeout);
int k_msgq_get(struct k_msgq *msgq, void *data, k_timeout_t timeout);
uint32_t k_msgq_num_free_get(struct k_msgq *msgq);
uint32_t k_msgq_num_used_get(struct k_msgq *msgq);

typedef long atomic_t;
typedef atomic_t atomic_val_t;
atomic_val_t atomic_get(const atomic_t *target);
// Both return the previous value.
atomic_val_t atomic_inc(atomic_t *target);
atomic_val_t atomic_clear(atomic_t *target);

// For the tests: what another thread does while the core's thread is between two steps. The first is called once an item
// has left the queue, and the second once atomic_clear has set its target to 0. Each is called one time.
extern void (*standin_got)(void), (*standin_cleared)(void);

uint32_t k_cycle_get_32(void);

// For the tests: the cycle count, which goes up by one each time it is read.
extern uint32_t standin_cycles;

// In Zephyr, k_panic ends the system and never returns, but the compiler does not know that. Here it jumps to
// `standin_panic` if a test has set it, and otherwise the test exits with status 4.
#define k_panic() standin_halt()
void standin_halt(void);
extern jmp_buf *standin_panic;

#endif
