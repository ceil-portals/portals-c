// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for the parts of Zephyr that zephyr/ether-ble-zephyr.c uses, for the tests on a development machine: it
// is not Zephyr. No thread runs here: an empty queue returns immediately, and the cycle count goes up by one on
// each read.
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/crypto.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>

uint32_t standin_cycles;
int standin_refs, standin_rand;
unsigned standin_rand_good;
const uint8_t *standin_rand_at;
size_t standin_rand_asked;
jmp_buf *standin_panic;
void (*standin_got)(void), (*standin_cleared)(void);
int (*standin_notify)(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *data, uint16_t len);

// ── the kernel ───────────────────────────────────────────────────────────────

static void meanwhile(void (**other)(void)) {
  void (*run)(void) = *other;
  *other = NULL;
  if (run) run();
}

int k_msgq_put(struct k_msgq *msgq, const void *data, k_timeout_t timeout) {
  (void)timeout;
  if (msgq->used_msgs == msgq->max_msgs) return -ENOMSG;
  memcpy(msgq->buffer + (msgq->first + msgq->used_msgs) % msgq->max_msgs * msgq->msg_size, data, msgq->msg_size);
  msgq->used_msgs++;
  return 0;
}

int k_msgq_get(struct k_msgq *msgq, void *data, k_timeout_t timeout) {
  if (!msgq->used_msgs) return timeout.ticks ? -EAGAIN : -ENOMSG;
  memcpy(data, msgq->buffer + msgq->first * msgq->msg_size, msgq->msg_size);
  msgq->first = (msgq->first + 1) % msgq->max_msgs;
  msgq->used_msgs--;
  meanwhile(&standin_got);
  return 0;
}

uint32_t k_msgq_num_free_get(struct k_msgq *msgq) {
  return msgq->max_msgs - msgq->used_msgs;
}
uint32_t k_msgq_num_used_get(struct k_msgq *msgq) {
  return msgq->used_msgs;
}

atomic_val_t atomic_inc(atomic_t *target) {
  return (*target)++;
}
atomic_val_t atomic_get(const atomic_t *target) {
  return *target;
}
atomic_val_t atomic_clear(atomic_t *target) {
  atomic_val_t value = *target;
  *target = 0;
  meanwhile(&standin_cleared);
  return value;
}

uint32_t k_cycle_get_32(void) {
  return ++standin_cycles;
}

void standin_halt(void) {
  if (standin_panic) longjmp(*standin_panic, 1);
  fprintf(stderr, "k_panic\n");
  exit(4);
}

// ── connections ──────────────────────────────────────────────────────────────

struct bt_conn {
  uint8_t index;
  uint16_t mtu;
  bool there;
};
static struct bt_conn conns[CONFIG_BT_MAX_CONN];

uint8_t bt_conn_index(const struct bt_conn *conn) {
  return conn->index;
}

// As Zephyr does it: each existing connection, with a reference held while `func` runs.
void bt_conn_foreach(enum bt_conn_type type, void (*func)(struct bt_conn *conn, void *data), void *data) {
  for (size_t i = 0; i < CONFIG_BT_MAX_CONN; i++) {
    if (!(type & BT_CONN_TYPE_LE) || !bt_conn_ref(&conns[i])) continue;
    func(&conns[i], data);
    bt_conn_unref(&conns[i]);
  }
}

struct bt_conn *bt_conn_ref(struct bt_conn *conn) {
  if (!conn->there) return NULL;
  standin_refs++;
  return conn;
}
void bt_conn_unref(struct bt_conn *conn) {
  (void)conn;
  standin_refs--;
}

struct bt_conn *standin_connect(uint8_t index, uint16_t mtu) {
  conns[index] = (struct bt_conn){ index, mtu, true };
  return &conns[index];
}
void standin_disconnect(struct bt_conn *conn) {
  standin_conn_cb.disconnected(conn, 0x13); // the other side ended it
  conn->there = false;
}

// ── GATT ─────────────────────────────────────────────────────────────────────

uint16_t bt_gatt_get_mtu(struct bt_conn *conn) {
  return conn->there ? conn->mtu : 0;
}
// As Zephyr does it: a notification longer than the ATT MTU minus 3 gets no buffer.
int bt_gatt_notify(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *data, uint16_t len) {
  if (!conn->there) return -ENOTCONN;
  return len + 3 > conn->mtu ? -ENOMEM : standin_notify(conn, attr, data, len);
}

int bt_rand(void *buf, size_t len) {
  static uint32_t seed = 88172645u;
  bool fails = standin_rand && !standin_rand_good;
  if (standin_rand && standin_rand_good) standin_rand_good--;
  standin_rand_at = buf;
  standin_rand_asked += len;
  for (size_t i = 0; i < (fails ? len / 2 : len); i++) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    ((uint8_t *)buf)[i] = (uint8_t)seed;
  }
  return fails ? standin_rand : 0;
}
