/*
 * Copyright (c) 2026 ZephyrDB Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * zdb_ts_export_lits() against the LittleFS backend (native_sim: plain,
 * compact records, bounded streams) and the FCB backend (QEMU mps2/an385).
 *
 * vectors.h holds samples and the bytes the lits-rs reference encoder makes
 * of them (scripts/lits_vectors), including blocks split because the clock
 * stepped back or the block was full. The sample's output is also checked by
 * decoding it with lits-convert.
 *
 * Streams persist on /lfs across tests, so every test uses its own name.
 * FCB keeps one log for every stream name and has no watermark, so the FCB
 * build runs a single golden case of its own.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>
#include <string.h>

#include <lits/lits.h>

#include "zephyrdb.h"
#include "vectors.h"

#if defined(CONFIG_ZDB_EVENTING)
/* Flush events wake the forwarder; rollover events report discarded data. */
static K_SEM_DEFINE(g_flushed, 0, 16);
static uint32_t g_rollovers;
static size_t g_rollover_bytes;
static uint64_t g_last_watermark_evt;

static void ts_listener(const zdb_ts_event_t *evt, void *user_ctx)
{
	ARG_UNUSED(user_ctx);
	switch (evt->type) {
	case ZDB_TS_EVENT_FLUSH:
		if ((evt->status == ZDB_OK) && (evt->flushed_bytes > 0U)) {
			k_sem_give(&g_flushed);
		}
		break;
	case ZDB_TS_EVENT_ROLLOVER:
		g_rollovers++;
		g_rollover_bytes += evt->truncated_bytes;
		break;
	case ZDB_TS_EVENT_WATERMARK:
		g_last_watermark_evt = evt->sample_ts_ms;
		break;
	default:
		break;
	}
}

static const zdb_ts_event_listener_t g_listeners[] = {
	{.notify = ts_listener},
};
#endif

static const zdb_cfg_t g_cfg = {
	.kv_backend_fs = NULL,
	.lfs_mount_point = "/lfs",
	.work_q = &k_sys_work_q,
#if defined(CONFIG_ZDB_EVENTING)
	.ts_event_listeners = g_listeners,
	.ts_event_listener_count = ARRAY_SIZE(g_listeners),
#endif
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

#if defined(CONFIG_ZDB_TS_BACKEND_FCB)

/*
 * FCB: the log is shared by every stream name and starts empty on each QEMU
 * boot, so it holds exactly these samples. Appends are written through.
 */
ZTEST(ts_lits, test_fcb_golden_temperature_file)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;
	zdb_status_t st;
	uint64_t mark;

	open_and_fill(&ts, "temp", temp_samples, ARRAY_SIZE(temp_samples), true);
	cfg.value_format = LITS_FMT_INT_BASE10(-1);
	cfg.include_name = true;
	cfg.unit = "Cel";
	cfg.file_framing = true;
	st = zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res);
	zassert_equal(st, ZDB_OK, "export: %d after %u samples", st, res.samples);
	assert_bytes(g_cap.data, g_cap.len, temp_file, sizeof(temp_file), "temp file");
	zassert_equal(res.samples, ARRAY_SIZE(temp_samples));

	/* No watermark on FCB: the caller keeps last_ts_ms and windows from it. */
	zassert_equal(zdb_ts_watermark_get(&ts, &mark), ZDB_ERR_UNSUPPORTED);
	cfg = base_cfg();
	zassert_equal(zdb_ts_export_lits(&ts,
					 (zdb_ts_window_t){.from_ts_ms = temp_samples[49].ts_ms + 1U,
							   .to_ts_ms = UINT64_MAX},
					 &cfg, &res),
		      ZDB_OK);
	zassert_equal(res.samples, 10U);
	(void)zdb_ts_close(&ts);
}

#else /* LittleFS */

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

/* Exports blocks and a file, and compares both with the reference encoder. */
static void assert_golden_split(zdb_ts_t *ts, zdb_ts_lits_export_cfg_t cfg,
				const uint8_t *blocks, size_t blocks_len,
				const size_t *lens, size_t count, const uint8_t *file,
				size_t file_len)
{
	zdb_ts_lits_export_result_t res;

	zassert_true(count > 1U, "vector does not split");
	zassert_equal(zdb_ts_export_lits(ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	zassert_equal(res.blocks, count);
	for (size_t i = 0; i < count; i++) {
		zassert_equal(g_cap.call_len[i], lens[i], "block %zu length", i);
	}
	assert_bytes(g_cap.data, g_cap.len, blocks, blocks_len, "blocks");

	g_cap.len = 0;
	g_cap.calls = 0;
	cfg.file_framing = true;
	zassert_equal(zdb_ts_export_lits(ts, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	assert_bytes(g_cap.data, g_cap.len, file, file_len, "file");
}

/* Full blocks split where lits-rs splits them, with metadata in every block. */
ZTEST(ts_lits, test_golden_full_blocks_repeat_metadata)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();

	open_and_fill(&ts, "split", split_samples, ARRAY_SIZE(split_samples), true);
	cfg.value_format = LITS_FMT_INT_BASE10(-1);
	cfg.block_size = 32;
	cfg.include_name = true;
	cfg.unit = "Cel";
	cfg.repeat_metadata = true;
	assert_golden_split(&ts, cfg, split_blocks, sizeof(split_blocks), split_block_lens,
			    ARRAY_SIZE(split_block_lens), split_file, sizeof(split_file));
	(void)zdb_ts_close(&ts);
}

/* The same with a noisy signal, which uses bit-packed groups. */
ZTEST(ts_lits, test_golden_full_blocks_packed)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();

	open_and_fill(&ts, "noise", noise_samples, ARRAY_SIZE(noise_samples), true);
	cfg.block_size = 48;
	assert_golden_split(&ts, cfg, noise_blocks, sizeof(noise_blocks), noise_block_lens,
			    ARRAY_SIZE(noise_block_lens), noise_file, sizeof(noise_file));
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

/*
 * Export one stream while another is open and being written: the sink
 * appends to stream A for every block of stream B it receives.
 */
#if CONFIG_ZDB_TS_MAX_STREAMS >= 2
struct ms_ctx {
	zdb_ts_t *other;
	uint64_t next_ts;
	struct capture *cap;
};

static zdb_status_t appending_sink(const uint8_t *data, size_t len, void *user_ctx)
{
	struct ms_ctx *m = user_ctx;
	zdb_ts_sample_i64_t s = {.ts_ms = m->next_ts, .value = 7};

	m->next_ts += 1000U;
	zassert_equal(zdb_ts_append_i64(m->other, &s), ZDB_OK, "append to A from sink");
	return capture_sink(data, len, m->cap);
}

ZTEST(ts_lits, test_export_one_stream_while_appending_another)
{
	zdb_ts_t a, b;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;
	struct ms_ctx m = {.other = &a, .next_ts = 1000U, .cap = &g_cap};
	static uint8_t first[sizeof(g_cap.data)];
	size_t first_len;
	uint32_t blocks_b;

	open_and_fill(&a, "ms_a", temp_samples, 10, true);
	open_and_fill(&b, "ms_b", temp_samples, ARRAY_SIZE(temp_samples), false);

	cfg.block_size = 24;
	cfg.sink = appending_sink;
	cfg.user_ctx = &m;
	zassert_equal(zdb_ts_export_lits(&b, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	zassert_equal(res.samples, ARRAY_SIZE(temp_samples), "B intact");
	zassert_true(res.blocks > 1U);
	blocks_b = res.blocks;
	memcpy(first, g_cap.data, g_cap.len);
	first_len = g_cap.len;

	/* B's output does not depend on A's activity... */
	cfg = base_cfg();
	cfg.block_size = 24;
	zassert_equal(zdb_ts_export_lits(&b, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	assert_bytes(g_cap.data, g_cap.len, first, first_len, "B re-export");

	/* ...and A holds its own samples plus one per block of B. */
	cfg = base_cfg();
	zassert_equal(zdb_ts_export_lits(&a, ZDB_TS_WINDOW_ALL, &cfg, &res), ZDB_OK);
	zassert_equal(res.samples, 10U + blocks_b, "A: own samples plus one per block of B");

	(void)zdb_ts_close(&b);
	(void)zdb_ts_close(&a);
}
#endif /* CONFIG_ZDB_TS_MAX_STREAMS >= 2 */

#if defined(CONFIG_ZDB_EVENTING)
/*
 * Event-driven forwarding: a flush event wakes the forwarder, which exports
 * everything past the watermark and moves the watermark on.
 */
static uint32_t forward_new(zdb_ts_t *ts)
{
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;
	zdb_ts_window_t window = ZDB_TS_WINDOW_ALL;
	uint64_t mark;

	if (zdb_ts_watermark_get(ts, &mark) == ZDB_OK) {
		window.from_ts_ms = mark + 1U;
	}
	zassert_equal(zdb_ts_export_lits(ts, window, &cfg, &res), ZDB_OK);
	if (res.samples > 0U) {
		zassert_equal(zdb_ts_watermark_set(ts, res.last_ts_ms), ZDB_OK);
		zassert_equal(g_last_watermark_evt, res.last_ts_ms, "watermark event");
	}
	return res.samples;
}

ZTEST(ts_lits, test_flush_event_drives_export)
{
	zdb_ts_t ts;
	uint32_t sent = 0U;

	k_sem_reset(&g_flushed);
	zassert_equal(zdb_ts_open(&g_db, "evt", &ts), ZDB_OK);

	for (size_t i = 0; i < ARRAY_SIZE(temp_samples); i += 20U) {
		zassert_equal(zdb_ts_append_batch_i64(&ts, &temp_samples[i], 20), ZDB_OK);
		zassert_equal(zdb_ts_flush_sync(&ts, K_SECONDS(2)), ZDB_OK);
		while (k_sem_take(&g_flushed, K_NO_WAIT) == 0) {
			sent += forward_new(&ts);
		}
	}
	zassert_equal(sent, ARRAY_SIZE(temp_samples), "each sample sent exactly once");
	zassert_equal(forward_new(&ts), 0U, "nothing left");
	(void)zdb_ts_close(&ts);
}
#endif /* CONFIG_ZDB_EVENTING */

#if defined(CONFIG_ZDB_TS_ROLLOVER)
/*
 * A bounded stream that rolls over before the forwarder catches up loses
 * unsent samples. The rollover event says data went; the export from the
 * watermark resumes at the oldest retained sample, and the gap shows how much.
 */
ZTEST(ts_lits, test_rollover_past_watermark_is_detectable)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_cfg_t cfg = base_cfg();
	zdb_ts_lits_export_result_t res;
	zdb_ts_window_t window = ZDB_TS_WINDOW_ALL;
	const uint32_t retained = (CONFIG_ZDB_TS_ROLLOVER_SEGMENT_BYTES / 28U) *
				  CONFIG_ZDB_TS_ROLLOVER_MAX_SEGMENTS;
	const uint32_t backlog = 3U * retained;
	uint64_t mark;

	zassert_equal(zdb_ts_open(&g_db, "roll", &ts), ZDB_OK);
	for (uint32_t i = 0; i < 10U; i++) {
		zdb_ts_sample_i64_t s = {.ts_ms = 1000U * (i + 1U), .value = i};

		zassert_equal(zdb_ts_append_i64(&ts, &s), ZDB_OK);
	}
	zassert_equal(zdb_ts_flush_sync(&ts, K_SECONDS(2)), ZDB_OK);
	zassert_equal(zdb_ts_export_lits(&ts, window, &cfg, &res), ZDB_OK);
	zassert_equal(res.samples, 10U);
	zassert_equal(zdb_ts_watermark_set(&ts, res.last_ts_ms), ZDB_OK);

	/* The uplink is down: the backlog outgrows the stream's bound. */
	g_rollovers = 0U;
	g_rollover_bytes = 0U;
	for (uint32_t i = 10U; i < 10U + backlog; i++) {
		zdb_ts_sample_i64_t s = {.ts_ms = 1000U * (i + 1U), .value = i};

		zassert_equal(zdb_ts_append_i64(&ts, &s), ZDB_OK);
	}
	zassert_equal(zdb_ts_flush_sync(&ts, K_SECONDS(2)), ZDB_OK);
	zassert_true(g_rollovers > 0U, "rollover reported");
	zassert_true(g_rollover_bytes > 0U);

	zassert_equal(zdb_ts_watermark_get(&ts, &mark), ZDB_OK);
	window.from_ts_ms = mark + 1U;
	cfg = base_cfg();
	zassert_equal(zdb_ts_export_lits(&ts, window, &cfg, &res), ZDB_OK);
	zassert_true(res.samples < backlog, "some of the backlog is gone");
	zassert_true(res.samples <= retained);
	/* Expected next sample is mark + 1 s; the export starts later. */
	zassert_true(res.first_ts_ms > mark + 1000U, "gap after watermark");
	zassert_equal((res.first_ts_ms - mark) / 1000U - 1U, backlog - res.samples,
		      "gap length matches the samples lost");
	(void)zdb_ts_close(&ts);
}
#endif /* CONFIG_ZDB_TS_ROLLOVER */

#endif /* CONFIG_ZDB_TS_BACKEND_FCB */
