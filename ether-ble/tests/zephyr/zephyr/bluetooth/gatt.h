// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for Zephyr's <zephyr/bluetooth/gatt.h>, for the tests on a development machine: it is not Zephyr.
#ifndef STANDIN_GATT_H
#define STANDIN_GATT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>

struct bt_gatt_attr;
typedef ssize_t (*bt_gatt_attr_read_func_t)(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                            uint16_t offset);
typedef ssize_t (*bt_gatt_attr_write_func_t)(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                             uint16_t len, uint16_t offset, uint8_t flags);

struct bt_gatt_attr {
  const struct bt_uuid *uuid;
  bt_gatt_attr_read_func_t read;
  bt_gatt_attr_write_func_t write;
  void *user_data;
  uint16_t handle;
  uint16_t perm;
};

struct bt_gatt_service_static {
  const struct bt_gatt_attr *attrs;
  size_t attr_count;
};

struct bt_gatt_chrc {
  const struct bt_uuid *uuid;
  uint16_t value_handle;
  uint8_t properties;
};

#define BT_GATT_ERR(_att_err) (-(_att_err))

enum { BT_GATT_WRITE_FLAG_PREPARE = 1, BT_GATT_WRITE_FLAG_CMD = 2, BT_GATT_WRITE_FLAG_EXECUTE = 4 };

#define BT_GATT_PERM_NONE 0
#define BT_GATT_PERM_READ 1
#define BT_GATT_PERM_WRITE 2

#define BT_GATT_CHRC_WRITE_WITHOUT_RESP 0x04
#define BT_GATT_CHRC_WRITE 0x08
#define BT_GATT_CHRC_NOTIFY 0x10

#define BT_GATT_PRIMARY_SERVICE(_service) { .uuid = BT_UUID_GATT_PRIMARY, .perm = BT_GATT_PERM_READ, .user_data = (void *)(_service) }
#define BT_GATT_CHARACTERISTIC(_uuid, _props, _perm, _read, _write, _user_data)                                               \
  { .uuid = BT_UUID_GATT_CHRC, .perm = BT_GATT_PERM_READ, .user_data = (struct bt_gatt_chrc[]){ { (_uuid), 0, (_props) } } }, \
  { .uuid = (_uuid), .perm = (_perm), .read = (_read), .write = (_write), .user_data = (_user_data) }
#define BT_GATT_CCC(_changed, _perm) { .uuid = BT_UUID_GATT_CCC, .perm = (_perm) }
#define BT_GATT_SERVICE_DEFINE(_name, ...)                    \
  const struct bt_gatt_attr attr_##_name[] = { __VA_ARGS__ }; \
  const struct bt_gatt_service_static _name = { attr_##_name, sizeof attr_##_name / sizeof attr_##_name[0] }

uint16_t bt_gatt_get_mtu(struct bt_conn *conn);
int bt_gatt_notify(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *data, uint16_t len);

// For the tests: the result of a notification, which the test decides.
extern int (*standin_notify)(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *data, uint16_t len);

#endif
