/*
 * Copyright (c) 2026 ZephyrDB Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * Storage upgrade test: data written under one Zephyr release must stay
 * readable and writable under a newer one.
 *
 * The tests are steps that share the simulated flash and run in name order:
 *
 *   test_1_write            store a known data set
 *   test_2_verify           check it without modifying it
 *   test_3_continue         keep using the storage: update, add, delete
 *   test_4_verify_continued check the result
 *
 * Twister runs all four in one image. tests/upgrade/run_pairs.py runs step 1
 * in an image built with an older Zephyr release and the others in an image
 * built with a newer one, on the same flash file.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>
#include <zephyr/device.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/version.h>
#include <stdio.h>
#include <string.h>

#include "zephyrdb.h"

#if defined(CONFIG_ZDB_KV_BACKEND_ZMS)
#include <zephyr/kvss/zms.h>
static struct zms_fs g_backend;
#else
#include <zephyr/kvss/nvs.h>
static struct nvs_fs g_backend;
#endif

#if defined(CONFIG_ZDB_TS_BACKEND_FCB)
BUILD_ASSERT(CONFIG_ZDB_TS_FCB_FLASH_AREA_ID == PARTITION_ID(fcb_partition),
	     "FCB is not on fcb_partition");
#endif

/* Enough rewrites to recycle every KV sector several times. */
#define KV_KEYS    24U
#define KV_ROUNDS  40U
#define KV_DELETED 4U

#define TS_BASE_MS   1000U
#define TS_STEP_MS   10U
#define TS_SAMPLES   300U
#define TS_ADDED     150U
#define TS_WATERMARK (TS_BASE_MS + (290U * TS_STEP_MS))

static const char long_text[] = "stored by one Zephyr release and read by another";

static zdb_cfg_t g_cfg = {
	.kv_backend_fs = NULL,
	.lfs_mount_point = "/lfs",
	.work_q = &k_sys_work_q,
};

ZDB_DEFINE_STATIC(g_db, g_cfg);

static void *upgrade_setup(void)
{
	struct flash_pages_info info;
	int rc;

	g_backend.flash_device = PARTITION_DEVICE(storage_partition);
	zassert_true(device_is_ready(g_backend.flash_device), "storage device not ready");
	g_backend.offset = PARTITION_OFFSET(storage_partition);
	rc = flash_get_page_info_by_offs(g_backend.flash_device, g_backend.offset, &info);
	zassert_equal(rc, 0, "flash page info failed: %d", rc);
	g_backend.sector_size = info.size;
	g_backend.sector_count = 3U;

#if defined(CONFIG_ZDB_KV_BACKEND_ZMS)
	rc = zms_mount(&g_backend);
#else
	rc = nvs_mount(&g_backend);
#endif
	zassert_equal(rc, 0, "KV backend mount failed: %d", rc);
	g_cfg.kv_backend_fs = &g_backend;
	return NULL;
}

static void upgrade_before(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_equal(zdb_init(&g_db, &g_cfg), ZDB_OK, "zdb_init failed");
}

static void upgrade_after(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)zdb_deinit(&g_db);
}

ZTEST_SUITE(upgrade, NULL, upgrade_setup, upgrade_before, upgrade_after, NULL);

static uint32_t kv_value(uint32_t key, uint32_t round)
{
	return (key << 24) ^ (round * 0x01010101U) ^ 0xA5000000U;
}

/* Rewrite every key once per round, leaving the last round's values. */
static void kv_churn(zdb_kv_t *kv, uint32_t first_round, uint32_t rounds)
{
	for (uint32_t r = first_round; r < (first_round + rounds); r++) {
		for (uint32_t k = 0U; k < KV_KEYS; k++) {
			char key[8];
			uint32_t value = kv_value(k, r);
			zdb_status_t rc;

			snprintf(key, sizeof(key), "k%02u", k);
			rc = zdb_kv_set(kv, key, &value, sizeof(value));
			zassert_equal(rc, ZDB_OK, "set %s round %u: %d", key, r, rc);
		}
	}
}

static void kv_check(zdb_kv_t *kv, uint32_t last_round, size_t expected_keys)
{
	zdb_kv_iter_t iter;
	size_t seen = 0U;
	zdb_status_t rc;

	for (uint32_t k = 0U; k < KV_KEYS; k++) {
		char key[8];
		uint32_t value = 0U;
		size_t len = 0U;

		snprintf(key, sizeof(key), "k%02u", k);
		rc = zdb_kv_get(kv, key, &value, sizeof(value), &len);
		zassert_equal(rc, ZDB_OK, "get %s: %d", key, rc);
		zassert_equal(len, sizeof(value), "%s has length %zu", key, len);
		zassert_equal(value, kv_value(k, last_round), "%s is 0x%08x", key, value);
	}

	/* The persisted key index must list exactly the live keys. */
	zassert_equal(zdb_kv_iter_open(kv, &iter), ZDB_OK);
	while (true) {
		char key[CONFIG_ZDB_MAX_KEY_LEN + 1U];
		uint8_t value[96];
		size_t key_len;
		size_t value_len;

		rc = zdb_kv_iter_next(&iter, key, sizeof(key), &key_len,
				      value, sizeof(value), &value_len);
		if (rc != ZDB_OK) {
			break;
		}
		seen++;
	}
	zassert_equal(rc, ZDB_ERR_NOT_FOUND, "iteration ended with %d", rc);
	zassert_equal(zdb_kv_iter_close(&iter), ZDB_OK);
	zassert_equal(seen, expected_keys, "iterated %zu keys, expected %zu", seen,
		      expected_keys);
}

static void kv_check_fixed(zdb_kv_t *kv)
{
	char text[sizeof(long_text)];
	uint8_t byte;
	size_t len = 99U;

	zassert_equal(zdb_kv_get_str(kv, "text", text, sizeof(text), &len), ZDB_OK);
	zassert_str_equal(text, long_text);
	zassert_equal(zdb_kv_get(kv, "empty", &byte, sizeof(byte), &len), ZDB_OK);
	zassert_equal(len, 0U, "empty value has length %zu", len);

	for (uint32_t i = 0U; i < KV_DELETED; i++) {
		char key[8];

		snprintf(key, sizeof(key), "gone%u", i);
		zassert_equal(zdb_kv_get(kv, key, &byte, sizeof(byte), &len),
			      ZDB_ERR_NOT_FOUND, "deleted key %s is back", key);
	}
}

static zdb_ts_sample_i64_t ts_sample(uint32_t i)
{
	return (zdb_ts_sample_i64_t){
		.ts_ms = TS_BASE_MS + ((uint64_t)i * TS_STEP_MS),
		.value = ((int64_t)i * 7) - 500,
	};
}

static void ts_append(zdb_ts_t *ts, uint32_t first, uint32_t count)
{
	for (uint32_t i = first; i < (first + count); i++) {
		zdb_ts_sample_i64_t sample = ts_sample(i);
		zdb_status_t rc = zdb_ts_append_i64(ts, &sample);

		zassert_equal(rc, ZDB_OK, "append %u: %d", i, rc);
	}
	zassert_equal(zdb_ts_flush_sync(ts, K_SECONDS(5)), ZDB_OK);
}

/*
 * Check that the stream is one unbroken run of samples ending at @p total - 1,
 * and return its length. A bounded stream may have dropped its oldest ones.
 */
static uint32_t ts_check(zdb_ts_t *ts, uint32_t total)
{
	zdb_cursor_t cursor;
	zdb_ts_sample_i64_t sample;
	uint32_t count = 0U;
	uint32_t next = 0U;
	zdb_status_t rc;

	zassert_equal(zdb_ts_cursor_open(ts, ZDB_TS_WINDOW_ALL, NULL, NULL, &cursor), ZDB_OK);
	while ((rc = zdb_ts_cursor_next_sample(&cursor, &sample)) == ZDB_OK) {
		zdb_ts_sample_i64_t want;

		if (count == 0U) {
			next = (uint32_t)((sample.ts_ms - TS_BASE_MS) / TS_STEP_MS);
		}
		want = ts_sample(next);
		zassert_equal(sample.ts_ms, want.ts_ms, "sample %u has time %llu", next,
			      (unsigned long long)sample.ts_ms);
		zassert_equal(sample.value, want.value, "sample %u has value %lld", next,
			      (long long)sample.value);
		next++;
		count++;
	}
	zassert_equal(rc, ZDB_ERR_NOT_FOUND, "cursor ended with %d", rc);
	zassert_equal(zdb_cursor_close(&cursor), ZDB_OK);
	zassert_equal(next, total, "stream ends at sample %u, expected %u", next, total);
	if (!IS_ENABLED(CONFIG_ZDB_TS_ROLLOVER)) {
		zassert_equal(count, total, "%u samples, expected %u", count, total);
	}
	return count;
}

static void doc_write(const char *id, int64_t number)
{
	static const uint8_t bytes[] = {0x00U, 0xFFU, 0x10U, 0x80U, 0x7FU};
	zdb_doc_t doc;

	zassert_equal(zdb_doc_create(&g_db, "devices", id, &doc), ZDB_OK);
	zassert_equal(zdb_doc_field_set_i64(&doc, "number", number), ZDB_OK);
	zassert_equal(zdb_doc_field_set_f64(&doc, "ratio", 0.15625), ZDB_OK);
	zassert_equal(zdb_doc_field_set_string(&doc, "text", long_text), ZDB_OK);
	zassert_equal(zdb_doc_field_set_bool(&doc, "enabled", true), ZDB_OK);
	zassert_equal(zdb_doc_field_set_bytes(&doc, "bytes", bytes, sizeof(bytes)), ZDB_OK);
	zassert_equal(zdb_doc_save(&doc), ZDB_OK, "saving %s failed", id);
	zassert_equal(zdb_doc_close(&doc), ZDB_OK);
}

static void doc_check(const char *id, int64_t number)
{
	static const uint8_t bytes[] = {0x00U, 0xFFU, 0x10U, 0x80U, 0x7FU};
	const char *text = NULL;
	zdb_bytes_t blob = {0};
	bool enabled = false;
	int64_t got = 0;
	double ratio = 0.0;
	zdb_doc_t doc;
	zdb_status_t rc = zdb_doc_open(&g_db, "devices", id, &doc);

	zassert_equal(rc, ZDB_OK, "opening %s: %d", id, rc);
	zassert_equal(zdb_doc_field_get_i64(&doc, "number", &got), ZDB_OK);
	zassert_equal(got, number, "%s number is %lld", id, (long long)got);
	zassert_equal(zdb_doc_field_get_f64(&doc, "ratio", &ratio), ZDB_OK);
	zassert_true(ratio == 0.15625, "%s ratio changed", id);
	zassert_equal(zdb_doc_field_get_string(&doc, "text", &text), ZDB_OK);
	zassert_str_equal(text, long_text);
	zassert_equal(zdb_doc_field_get_bool(&doc, "enabled", &enabled), ZDB_OK);
	zassert_true(enabled);
	zassert_equal(zdb_doc_field_get_bytes(&doc, "bytes", &blob), ZDB_OK);
	zassert_equal(blob.len, sizeof(bytes));
	zassert_mem_equal(blob.data, bytes, sizeof(bytes));
	zassert_equal(zdb_doc_close(&doc), ZDB_OK);
}

static void doc_check_absent(const char *id)
{
	zdb_doc_t doc;

	zassert_equal(zdb_doc_open(&g_db, "devices", id, &doc), ZDB_ERR_NOT_FOUND,
		      "deleted document %s is back", id);
}

/* k*, text, empty, writer, ts_count */
#define KV_LIVE (KV_KEYS + 4U)

ZTEST(upgrade, test_1_write)
{
	zdb_kv_t kv;
	zdb_ts_t ts;
	uint32_t count;

	zassert_equal(zdb_kv_open(&g_db, "app", &kv), ZDB_OK);
	zassert_equal(zdb_kv_set_str(&kv, "text", long_text), ZDB_OK);
	zassert_equal(zdb_kv_set(&kv, "empty", NULL, 0U), ZDB_OK);
	for (uint32_t i = 0U; i < KV_DELETED; i++) {
		char key[8];

		snprintf(key, sizeof(key), "gone%u", i);
		zassert_equal(zdb_kv_set(&kv, key, &i, sizeof(i)), ZDB_OK);
	}
	kv_churn(&kv, 0U, KV_ROUNDS);
	for (uint32_t i = 0U; i < KV_DELETED; i++) {
		char key[8];

		snprintf(key, sizeof(key), "gone%u", i);
		zassert_equal(zdb_kv_delete(&kv, key), ZDB_OK);
	}

	zassert_equal(zdb_ts_open(&g_db, "metrics", &ts), ZDB_OK);
	ts_append(&ts, 0U, TS_SAMPLES);
	/* FCB keeps no watermark. */
	if (IS_ENABLED(CONFIG_ZDB_TS_BACKEND_LITTLEFS)) {
		zassert_equal(zdb_ts_watermark_set(&ts, TS_WATERMARK), ZDB_OK);
	}
	count = ts_check(&ts, TS_SAMPLES);
	zassert_equal(zdb_ts_close(&ts), ZDB_OK);

	doc_write("keep", 1234567890123LL);
	doc_write("update", -1);
	doc_write("gone", 0);
	zassert_equal(zdb_doc_delete(&g_db, "devices", "gone"), ZDB_OK);

	zassert_equal(zdb_kv_set(&kv, "ts_count", &count, sizeof(count)), ZDB_OK);
	zassert_equal(zdb_kv_set_str(&kv, "writer", KERNEL_VERSION_STRING), ZDB_OK);
	kv_check(&kv, KV_ROUNDS - 1U, KV_LIVE);
	zassert_equal(zdb_kv_close(&kv), ZDB_OK);
}

ZTEST(upgrade, test_2_verify)
{
	char writer[32];
	zdb_kv_t kv;
	zdb_ts_t ts;
	uint32_t stored = 0U;
	uint32_t count;
	uint64_t mark = 0U;
	size_t truncated = 1U;
	size_t len;
	zdb_status_t rc;

	zassert_equal(zdb_kv_open(&g_db, "app", &kv), ZDB_OK);
	rc = zdb_kv_get_str(&kv, "writer", writer, sizeof(writer), &len);
	zassert_equal(rc, ZDB_OK, "no data set found: %d", rc);
	TC_PRINT("data written by Zephyr %s, read by Zephyr %s\n", writer,
		 KERNEL_VERSION_STRING);

	kv_check(&kv, KV_ROUNDS - 1U, KV_LIVE);
	kv_check_fixed(&kv);
	zassert_equal(zdb_kv_get(&kv, "ts_count", &stored, sizeof(stored), &len), ZDB_OK);
	zassert_equal(zdb_kv_close(&kv), ZDB_OK);

	zassert_equal(zdb_ts_open(&g_db, "metrics", &ts), ZDB_OK);
	count = ts_check(&ts, TS_SAMPLES);
	zassert_equal(count, stored, "%u samples, %u were stored", count, stored);
	if (IS_ENABLED(CONFIG_ZDB_TS_BACKEND_LITTLEFS)) {
		zassert_equal(zdb_ts_watermark_get(&ts, &mark), ZDB_OK);
		zassert_equal(mark, TS_WATERMARK);
		zassert_equal(zdb_ts_recover_stream(&ts, &truncated), ZDB_OK);
		zassert_equal(truncated, 0U, "recovery truncated %zu bytes", truncated);
	}
	zassert_equal(zdb_ts_close(&ts), ZDB_OK);

	doc_check("keep", 1234567890123LL);
	doc_check("update", -1);
	doc_check_absent("gone");
	zassert_equal(zdb_health(&g_db), ZDB_HEALTH_OK, "health degraded");
}

ZTEST(upgrade, test_3_continue)
{
	zdb_doc_t doc;
	zdb_kv_t kv;
	zdb_ts_t ts;

	zassert_equal(zdb_kv_open(&g_db, "app", &kv), ZDB_OK);
	kv_churn(&kv, KV_ROUNDS, KV_ROUNDS);
	zassert_equal(zdb_kv_set_str(&kv, "added", "new"), ZDB_OK);
	zassert_equal(zdb_kv_delete(&kv, "ts_count"), ZDB_OK);
	zassert_equal(zdb_kv_close(&kv), ZDB_OK);

	zassert_equal(zdb_ts_open(&g_db, "metrics", &ts), ZDB_OK);
	ts_append(&ts, TS_SAMPLES, TS_ADDED);
	zassert_equal(zdb_ts_close(&ts), ZDB_OK);

	zassert_equal(zdb_doc_open(&g_db, "devices", "update", &doc), ZDB_OK);
	zassert_equal(zdb_doc_field_set_i64(&doc, "number", 42), ZDB_OK);
	zassert_equal(zdb_doc_save(&doc), ZDB_OK);
	zassert_equal(zdb_doc_close(&doc), ZDB_OK);
	doc_write("added", 7);
}

ZTEST(upgrade, test_4_verify_continued)
{
	zdb_kv_t kv;
	zdb_ts_t ts;

	zassert_equal(zdb_kv_open(&g_db, "app", &kv), ZDB_OK);
	/* "added" replaced "ts_count". */
	kv_check(&kv, (2U * KV_ROUNDS) - 1U, KV_LIVE);
	kv_check_fixed(&kv);
	zassert_equal(zdb_kv_close(&kv), ZDB_OK);

	zassert_equal(zdb_ts_open(&g_db, "metrics", &ts), ZDB_OK);
	(void)ts_check(&ts, TS_SAMPLES + TS_ADDED);
	zassert_equal(zdb_ts_close(&ts), ZDB_OK);

	doc_check("keep", 1234567890123LL);
	doc_check("update", 42);
	doc_check("added", 7);
	doc_check_absent("gone");
	zassert_equal(zdb_health(&g_db), ZDB_HEALTH_OK, "health degraded");
}
