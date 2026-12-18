/*
 * Copyright (c) 2026 ZephyrDB Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * zdb_ts_export_lits() against the LittleFS backend.
 *
 * vectors.h holds samples and the bytes the lits-rs reference encoder makes
 * of them (scripts/lits_vectors). The golden cases split blocks only where
 * the clock steps back; size-driven splitting is checked structurally here
 * and by decoding the sample's output with lits-convert.
 *
 * Streams persist on /lfs across tests, so every test uses its own name.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>
#include <string.h>

#include <lits/lits.h>

#include "zephyrdb.h"
#include "vectors.h"

static const zdb_cfg_t g_cfg = {
	.kv_backend_fs = NULL,
	.lfs_mount_point = "/lfs",
	.work_q = &k_sys_work_q,
};

ZDB_DEFINE_STATIC(g_db, g_cfg);

/* Collects sink output: the bytes, and where each call started. */
struct capture {
	uint8_t data[1024];
	size_t len;
	size_t call_off[32];
	size_t call_len[32];
	size_t calls;
	zdb_status_t fail_on_call; /* ZDB_OK = never fail */
	size_t fail_at;
};

static struct capture g_cap;
static uint8_t g_block[256];

static zdb_status_t capture_sink(const uint8_t *data, size_t len, void *user_ctx)
{
	struct capture *c = user_ctx;

	if ((c->fail_on_call != ZDB_OK) && (c->calls == c->fail_at)) {
		return c->fail_on_call;
	}
	zassert_true(c->len + len <= sizeof(c->data), "capture overflow");
	zassert_true(c->calls < ARRAY_SIZE(c->call_off), "too many sink calls");
	memcpy(&c->data[c->len], data, len);
	c->call_off[c->calls] = c->len;
	c->call_len[c->calls] = len;
	c->calls++;
	c->len += len;
	return ZDB_OK;
}

static zdb_ts_lits_export_cfg_t base_cfg(void)
{
	memset(&g_cap, 0, sizeof(g_cap));
	return (zdb_ts_lits_export_cfg_t){
		.value_format = LITS_FMT_I64,
		.time_unit = LITS_TIME_SECONDS(3),
		.time_zone = LITS_TZ_UNKNOWN,
		.block_buf = g_block,
		.block_size = sizeof(g_block),
		.sink = capture_sink,
		.user_ctx = &g_cap,
	};
}

static void lits_before(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_equal(zdb_init(&g_db, &g_cfg), ZDB_OK, "zdb_init failed");
}

static void lits_after(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)zdb_deinit(&g_db);
}

ZTEST_SUITE(ts_lits, NULL, NULL, lits_before, lits_after, NULL);

static void open_and_fill(zdb_ts_t *ts, const char *name, const zdb_ts_sample_i64_t *samples,
			  size_t count, bool flush)
{
	zassert_equal(zdb_ts_open(&g_db, name, ts), ZDB_OK, "open %s", name);
	zassert_equal(zdb_ts_append_batch_i64(ts, samples, count), ZDB_OK, "append %s", name);
	if (flush) {
		zassert_equal(zdb_ts_flush_sync(ts, K_SECONDS(2)), ZDB_OK, "flush %s", name);
	}
}

static void assert_bytes(const uint8_t *got, size_t got_len, const uint8_t *want,
			 size_t want_len, const char *what)
{
	zassert_equal(got_len, want_len, "%s: %zu bytes, want %zu", what, got_len, want_len);
	for (size_t i = 0; i < want_len; i++) {
		zassert_equal(got[i], want[i], "%s: byte %zu is %02x, want %02x", what, i, got[i],
			      want[i]);
	}
}

/* Named "temp" with name+unit metadata, matching the lits-rs vector. */
ZTEST(ts_lits, test_golden_temperature_file_and_blocks)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg;
	zdb_ts_lits_export_result_t res;

	/* Half flushed, half still in the ingest buffer. */
	open_and_fill(&ts, "temp", temp_samples, 30, true);
	zassert_equal(zdb_ts_append_batch_i64(&ts, &temp_samples[30], 30), ZDB_OK);

	cfg = base_cfg();
	cfg.value_format = LITS_FMT_INT_BASE10(-1);
	cfg.include_name = true;
	cfg.unit = "Cel";
	cfg.file_framing = true;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	assert_bytes(g_cap.data, g_cap.len, temp_file, sizeof(temp_file), "temp file");
	zassert_equal(res.samples, ARRAY_SIZE(temp_samples));
	zassert_equal(res.samples_skipped, 0U);
	zassert_equal(res.blocks, 1U);
	zassert_equal(res.bytes, sizeof(temp_file));
	zassert_equal(res.first_ts_ms, temp_samples[0].ts_ms);
	zassert_equal(res.last_ts_ms, temp_samples[ARRAY_SIZE(temp_samples) - 1].ts_ms);

	cfg = base_cfg();
	cfg.value_format = LITS_FMT_INT_BASE10(-1);
	cfg.include_name = true;
	cfg.unit = "Cel";
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	zassert_equal(g_cap.calls, ARRAY_SIZE(temp_block_lens), "one sink call per block");
	assert_bytes(g_cap.data, g_cap.len, temp_blocks, sizeof(temp_blocks), "temp blocks");

	(void)zdb_ts_close(&ts);
}

/* 4 samples/s exported in whole seconds: the first of each second survives. */
ZTEST(ts_lits, test_golden_coarse_unit_skips_same_timestamp)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;

	open_and_fill(&ts, "subsec", subsec_samples, ARRAY_SIZE(subsec_samples), true);
	cfg.time_unit = LITS_TIME_SECONDS(0);
	cfg.file_framing = true;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	assert_bytes(g_cap.data, g_cap.len, subsec_file, sizeof(subsec_file), "subsec file");
	zassert_equal(res.samples, 5U);
	zassert_equal(res.samples_skipped, 15U);
	/* The skipped tail still counts as consumed, for the watermark. */
	zassert_equal(res.last_ts_ms, subsec_samples[ARRAY_SIZE(subsec_samples) - 1].ts_ms);
	(void)zdb_ts_close(&ts);
}

/* A clock step back ends the block and starts a new one. */
ZTEST(ts_lits, test_golden_clock_backwards_splits_block)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;

	open_and_fill(&ts, "backwards", backwards_samples, ARRAY_SIZE(backwards_samples), true);
	cfg.time_zone = LITS_TZ_RELATIVE;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	zassert_equal(res.blocks, ARRAY_SIZE(backwards_block_lens));
	for (size_t i = 0; i < ARRAY_SIZE(backwards_block_lens); i++) {
		zassert_equal(g_cap.call_len[i], backwards_block_lens[i], "block %zu length", i);
	}
	assert_bytes(g_cap.data, g_cap.len, backwards_blocks, sizeof(backwards_blocks),
		     "backwards blocks");

	cfg = base_cfg();
	cfg.time_zone = LITS_TZ_RELATIVE;
	cfg.file_framing = true;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	assert_bytes(g_cap.data, g_cap.len, backwards_file, sizeof(backwards_file),
		     "backwards file");
	(void)zdb_ts_close(&ts);
}

/* Size-driven splits: every block fits, every file trailer's CRC checks out. */
ZTEST(ts_lits, test_small_blocks_split_and_frame)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;
	size_t pos;

	open_and_fill(&ts, "small", temp_samples, ARRAY_SIZE(temp_samples), true);
	cfg.block_size = 24;
	cfg.include_name = true;
	cfg.repeat_metadata = true;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	zassert_equal(res.samples, ARRAY_SIZE(temp_samples));
	zassert_true(res.blocks > 1U, "expected several blocks, got %u", res.blocks);
	zassert_equal(g_cap.calls, res.blocks);
	for (size_t i = 0; i < g_cap.calls; i++) {
		const uint8_t *b = &g_cap.data[g_cap.call_off[i]];

		zassert_true(g_cap.call_len[i] <= cfg.block_size, "block %zu too big", i);
		zassert_equal(b[0] >> 5, LITS_VERSION, "block %zu version", i);
		/* Extension flag set in every block: the name repeats. */
		zassert_equal(b[1] & 1U, 1U, "block %zu lost its metadata", i);
	}

	cfg = base_cfg();
	cfg.block_size = 24;
	cfg.file_framing = true;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	zassert_mem_equal(g_cap.data, LITS_MAGIC, LITS_MAGIC_LEN);
	zassert_equal(g_cap.calls, 1U + 2U * res.blocks, "magic, then block + trailer pairs");
	pos = LITS_MAGIC_LEN;
	for (size_t i = 1; i < g_cap.calls; i += 2) {
		uint8_t trailer[LITS_TRAILER_LEN];
		size_t len = g_cap.call_len[i];

		zassert_equal(g_cap.call_off[i], pos);
		lits_block_trailer(&g_cap.data[pos], len, trailer);
		zassert_mem_equal(&g_cap.data[pos + len], trailer, LITS_TRAILER_LEN,
				  "trailer of block %zu", i / 2);
		pos += len + LITS_TRAILER_LEN;
	}
	zassert_equal(pos, g_cap.len);
	(void)zdb_ts_close(&ts);
}

/* Export, acknowledge with the watermark, then export only what is new. */
ZTEST(ts_lits, test_incremental_export_with_watermark)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;
	zdb_ts_window_t window = ZDB_TS_WINDOW_ALL;
	uint64_t mark;

	open_and_fill(&ts, "incr", temp_samples, 40, true);
	zassert_equal(zdb_ts_export_lits(&ts, window, &cfg, &res), ZDB_OK);
	zassert_equal(res.samples, 40U);
	zassert_equal(zdb_ts_watermark_set(&ts, res.last_ts_ms), ZDB_OK);

	zassert_equal(zdb_ts_append_batch_i64(&ts, &temp_samples[40], 20), ZDB_OK);
	zassert_equal(zdb_ts_watermark_get(&ts, &mark), ZDB_OK);
	window.from_ts_ms = mark + 1U;
	cfg = base_cfg();
	zassert_equal(zdb_ts_export_lits(&ts, window, &cfg, &res), ZDB_OK);
	zassert_equal(res.samples, 20U);
	zassert_equal(res.first_ts_ms, temp_samples[40].ts_ms);
	(void)zdb_ts_close(&ts);
}

ZTEST(ts_lits, test_empty_window_emits_nothing)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;
	zdb_ts_window_t window = {.from_ts_ms = 1, .to_ts_ms = 2};

	open_and_fill(&ts, "empty", temp_samples, 5, false);
	cfg.file_framing = true;
	zassert_equal(zdb_ts_export_lits(&ts, window, &cfg, &res), ZDB_OK);
	zassert_equal(g_cap.calls, 0U);
	zassert_equal(res.samples, 0U);
	zassert_equal(res.blocks, 0U);
	(void)zdb_ts_close(&ts);
}

ZTEST(ts_lits, test_rejects_bad_config)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg;
	static const zdb_ts_sample_i64_t big = {.ts_ms = 1000, .value = 1000};

	open_and_fill(&ts, "bad", &big, 1, false);

	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, NULL, NULL), ZDB_ERR_INVAL);
	cfg = base_cfg();
	cfg.sink = NULL;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, NULL), ZDB_ERR_INVAL);
	cfg = base_cfg();
	cfg.time_unit = LITS_TIME_MONTH;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, NULL), ZDB_ERR_INVAL);
	cfg = base_cfg();
	cfg.time_unit = LITS_TIME_SECONDS(6);
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, NULL), ZDB_ERR_INVAL);
	cfg = base_cfg();
	cfg.value_format = LITS_FMT_FLOAT;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, NULL), ZDB_ERR_INVAL);
	cfg = base_cfg();
	cfg.time_zone = 0x80;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, NULL), ZDB_ERR_INVAL);

	cfg = base_cfg();
	cfg.block_size = 6;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, NULL), ZDB_ERR_NOMEM);

	cfg = base_cfg();
	cfg.value_format = LITS_FMT_I8;
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, NULL),
		      ZDB_ERR_UNSUPPORTED, "1000 does not fit I8");
	(void)zdb_ts_close(&ts);
}

ZTEST(ts_lits, test_sink_error_stops_export)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;

	open_and_fill(&ts, "sinkerr", temp_samples, ARRAY_SIZE(temp_samples), true);
	cfg.block_size = 24;
	g_cap.fail_on_call = ZDB_ERR_IO;
	g_cap.fail_at = 1; /* the second block */
	zassert_equal(zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_ERR_IO);
	zassert_equal(res.blocks, 1U, "only the delivered block counts");
	zassert_equal(res.bytes, g_cap.len);
	(void)zdb_ts_close(&ts);
}
