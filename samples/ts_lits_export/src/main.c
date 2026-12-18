/*
 * Copyright (c) 2026 ZephyrDB contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Record a simulated temperature in a ZephyrDB stream and ship it off the
 * device as LiTS:
 *
 *  1. Dump the whole stream as a LiTS file ("lits:" lines, hex) and mark it
 *     consumed with the watermark.
 *  2. Keep recording. A TS flush event wakes a forwarder thread, which
 *     exports whatever is past the watermark as standalone blocks, one per
 *     network message ("msg:" lines, hex), the way a CoAP or LoRaWAN uplink
 *     would carry them, then moves the watermark on. Each sample is sent once.
 *
 * Rebuild and decode the file on the host with lits-rs:
 *
 *   grep '^lits: ' console.log | cut -d' ' -f2 | xxd -r -p > temperature.lits
 *   lits-convert decode temperature.lits
 *
 * "csv:" lines carry the source samples so the decoded output can be diffed
 * against them (scripts/lits_roundtrip.py does both).
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <lits/lits.h>

#include "zephyrdb.h"

#define STREAM         "temperature"
#define FIRST_BATCH    240U /* four hours at one sample per minute */
#define SECOND_BATCH   60U
#define CHUNK          20U  /* samples between explicit flushes in phase 2 */
#define START_MS       1765000000000ULL
#define INTERVAL_MS    60000U
#define FILE_BLOCK     128U /* e.g. a flash page */
#define MESSAGE_BLOCK  51U  /* smallest LoRaWAN payload (EU868, DR0) */
#define HEX_PER_LINE   32U

#define FORWARDER_STACK 3072
#define FORWARDER_PRIO  5

static K_SEM_DEFINE(g_flushed, 0, 1);  /* data reached storage */
static K_SEM_DEFINE(g_caught_up, 0, 1); /* forwarder sent everything */

/* Wake the forwarder; listeners run on the caller's time, so only signal. */
static void ts_listener(const zdb_ts_event_t *evt, void *user_ctx)
{
	ARG_UNUSED(user_ctx);
	if ((evt->type == ZDB_TS_EVENT_FLUSH) && (evt->status == ZDB_OK) &&
	    (evt->flushed_bytes > 0U)) {
		k_sem_give(&g_flushed);
	}
}

static const zdb_ts_event_listener_t g_listeners[] = {
	{.notify = ts_listener},
};

static const zdb_cfg_t g_cfg = {
	.lfs_mount_point = "/lfs",
	.work_q = &k_sys_work_q,
	.ts_event_listeners = g_listeners,
	.ts_event_listener_count = ARRAY_SIZE(g_listeners),
};

ZDB_DEFINE_STATIC(g_db, g_cfg);

static uint8_t g_file_block[FILE_BLOCK];
static uint8_t g_msg_block[MESSAGE_BLOCK];
static uint32_t g_rng = 1U;
static int64_t g_temp = 215; /* 21.5 degC in 0.1 degC */
static uint64_t g_ts_ms = START_MS;
static zdb_ts_sample_i64_t g_second[SECOND_BATCH];

/* Forwarder totals, read by main once it has caught up. */
static uint32_t g_messages;
static uint32_t g_sent_samples;
static size_t g_sent_bytes;
static uint32_t g_passes;

static void print_hex(const char *label, const uint8_t *data, size_t len)
{
	for (size_t off = 0U; off < len; off += HEX_PER_LINE) {
		printk("%s: ", label);
		for (size_t i = off; (i < len) && (i < off + HEX_PER_LINE); i++) {
			printk("%02x", data[i]);
		}
		printk("\n");
	}
}

static zdb_status_t file_sink(const uint8_t *data, size_t len, void *user_ctx)
{
	ARG_UNUSED(user_ctx);
	print_hex("lits", data, len);
	return ZDB_OK;
}

/* Each call is one finished block: hand it to the radio as one message. */
static zdb_status_t message_sink(const uint8_t *data, size_t len, void *user_ctx)
{
	ARG_UNUSED(user_ctx);
	printk("message %u: %u bytes\n", g_messages, (unsigned int)len);
	print_hex("msg", data, len);
	g_messages++;
	return ZDB_OK;
}

/* Slow random walk with the odd late sample, as a real sensor loop has. */
static zdb_ts_sample_i64_t next_sample(void)
{
	g_rng = g_rng * 1103515245U + 12345U;
	if (((g_rng >> 16) % 6U) == 0U) {
		g_temp += (int64_t)((g_rng >> 20) % 3U) - 1;
	}
	g_ts_ms += INTERVAL_MS + ((((g_rng >> 24) % 10U) == 0U) ? 1000U : 0U);
	return (zdb_ts_sample_i64_t){.ts_ms = g_ts_ms, .value = g_temp};
}

static void print_csv(const zdb_ts_sample_i64_t *s)
{
	printk("csv: %llu,%lld\n", (unsigned long long)s->ts_ms, (long long)s->value);
}

/* Export everything past the watermark as messages, then move it on. */
static void forward_pending(zdb_ts_t *ts)
{
	zdb_ts_lits_export_result_t res;
	zdb_ts_window_t window = ZDB_TS_WINDOW_ALL;
	uint64_t mark;
	const zdb_ts_lits_export_cfg_t cfg = {
		.value_format = LITS_FMT_INT_BASE10(-1),
		.time_unit = LITS_TIME_SECONDS(3),
		.time_zone = LITS_TZ_UNKNOWN,
		.include_name = true,
		.unit = "Cel",
		.repeat_metadata = true, /* any one message decodes alone */
		.block_buf = g_msg_block,
		.block_size = sizeof(g_msg_block),
		.sink = message_sink,
	};

	if (zdb_ts_watermark_get(ts, &mark) == ZDB_OK) {
		window.from_ts_ms = mark + 1U;
	}
	if (zdb_ts_export_lits(ts, window, &cfg, &res) != ZDB_OK) {
		printk("forwarder: export failed\n");
		return;
	}
	g_passes++;
	if (res.samples == 0U) {
		return;
	}
	/* A real forwarder sets this once the uplink confirms delivery. */
	(void)zdb_ts_watermark_set(ts, res.last_ts_ms);
	g_sent_samples += res.samples;
	g_sent_bytes += res.bytes;
	if (g_sent_samples >= SECOND_BATCH) {
		k_sem_give(&g_caught_up);
	}
}

static void forwarder(void *p1, void *p2, void *p3)
{
	zdb_ts_t ts;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	/* Its own handle on the stream main is writing; re-opening is allowed. */
	if (zdb_ts_open(&g_db, STREAM, &ts) != ZDB_OK) {
		printk("forwarder: open failed\n");
		return;
	}
	while (true) {
		k_sem_take(&g_flushed, K_FOREVER);
		forward_pending(&ts);
	}
}

K_THREAD_DEFINE(g_forwarder, FORWARDER_STACK, forwarder, NULL, NULL, NULL, FORWARDER_PRIO, 0,
		-1 /* started by main after phase 1 */);

int main(void)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_result_t res;
	zdb_status_t st;

	/* Unix-epoch ms in UTC, values in 0.1 degC. */
	const zdb_ts_lits_export_cfg_t cfg = {
		.value_format = LITS_FMT_INT_BASE10(-1),
		.time_unit = LITS_TIME_SECONDS(3),
		.time_zone = LITS_TZ_UNKNOWN,
		.include_name = true,
		.unit = "Cel",
		.file_framing = true,
		.block_buf = g_file_block,
		.block_size = sizeof(g_file_block),
		.sink = file_sink,
	};

	if ((zdb_init(&g_db, &g_cfg) != ZDB_OK) || (zdb_ts_open(&g_db, STREAM, &ts) != ZDB_OK)) {
		printk("ts_lits_export: FAIL init\n");
		return 0;
	}

	/* Phase 1: record, then ship the whole stream as one file. */
	for (uint32_t i = 0U; i < FIRST_BATCH; i++) {
		zdb_ts_sample_i64_t s = next_sample();

		if (zdb_ts_append_i64(&ts, &s) != ZDB_OK) {
			printk("ts_lits_export: FAIL append\n");
			return 0;
		}
		print_csv(&s);
	}
	if (zdb_ts_flush_sync(&ts, K_SECONDS(5)) != ZDB_OK) {
		printk("ts_lits_export: FAIL flush\n");
		return 0;
	}

	printk("--- file: %u samples, %u-byte blocks ---\n", FIRST_BATCH, FILE_BLOCK);
	st = zdb_ts_export_lits(&ts, ZDB_TS_WINDOW_ALL, &cfg, &res);
	if (st != ZDB_OK) {
		printk("ts_lits_export: FAIL export %d\n", st);
		return 0;
	}
	printk("file: %u samples, %u blocks, %u bytes (%u.%02u bytes/sample)\n", res.samples,
	       res.blocks, (unsigned int)res.bytes, (unsigned int)(res.bytes / res.samples),
	       (unsigned int)((res.bytes * 100U / res.samples) % 100U));
	(void)zdb_ts_watermark_set(&ts, res.last_ts_ms);

	/*
	 * Phase 2: keep recording; flush events drive the forwarder. Its output
	 * is the only console traffic until it catches up, and the source
	 * samples are printed afterwards so lines never interleave.
	 */
	printk("--- messages: flush-driven, %u-byte blocks ---\n", MESSAGE_BLOCK);
	k_sem_reset(&g_flushed);
	k_thread_start(g_forwarder);

	for (uint32_t i = 0U; i < SECOND_BATCH; i++) {
		g_second[i] = next_sample();
		if (zdb_ts_append_i64(&ts, &g_second[i]) != ZDB_OK) {
			printk("ts_lits_export: FAIL append\n");
			return 0;
		}
		if (((i + 1U) % CHUNK) == 0U) {
			(void)zdb_ts_flush_sync(&ts, K_SECONDS(5));
			k_sleep(K_MSEC(50)); /* let the forwarder run, as a radio would */
		}
	}

	if (k_sem_take(&g_caught_up, K_SECONDS(10)) != 0) {
		printk("ts_lits_export: FAIL forwarder sent %u of %u samples\n", g_sent_samples,
		       SECOND_BATCH);
		return 0;
	}
	for (uint32_t i = 0U; i < SECOND_BATCH; i++) {
		print_csv(&g_second[i]);
	}
	printk("messages: %u samples, %u messages, %u bytes, %u export passes\n",
	       g_sent_samples, g_messages, (unsigned int)g_sent_bytes, g_passes);
	if (g_sent_samples != SECOND_BATCH) {
		printk("ts_lits_export: FAIL sent %u samples, recorded %u\n", g_sent_samples,
		       SECOND_BATCH);
		return 0;
	}

	(void)zdb_ts_close(&ts);
	printk("ts_lits_export: PASS\n");
	return 0;
}
