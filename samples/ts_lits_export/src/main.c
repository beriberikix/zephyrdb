/*
 * Copyright (c) 2026 ZephyrDB contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Record a simulated temperature in a ZephyrDB stream and ship it off the
 * device as LiTS:
 *
 *  1. Dump the whole stream as a LiTS file ("lits:" lines, hex).
 *  2. Acknowledge it with the consumed watermark, record more samples, and
 *     export only the new ones as standalone blocks, one per network message
 *     ("msg:" lines, hex), the way a CoAP or LoRaWAN uplink would carry them.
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
#define START_MS       1765000000000ULL
#define INTERVAL_MS    60000U
#define FILE_BLOCK     128U /* e.g. a flash page */
#define MESSAGE_BLOCK  51U  /* smallest LoRaWAN payload (EU868, DR0) */
#define HEX_PER_LINE   32U

static const zdb_cfg_t g_cfg = {
	.lfs_mount_point = "/lfs",
	.work_q = &k_sys_work_q,
};

ZDB_DEFINE_STATIC(g_db, g_cfg);

static uint8_t g_block[FILE_BLOCK];
static uint32_t g_rng = 1U;
static int64_t g_temp = 215; /* 21.5 degC in 0.1 degC */
static uint64_t g_ts_ms = START_MS;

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
	uint32_t *count = user_ctx;

	printk("message %u: %u bytes\n", *count, (unsigned int)len);
	print_hex("msg", data, len);
	(*count)++;
	return ZDB_OK;
}

/* Slow random walk with the odd late sample, as a real sensor loop has. */
static int record(zdb_ts_t *ts, uint32_t count)
{
	for (uint32_t i = 0U; i < count; i++) {
		zdb_ts_sample_i64_t s;

		g_rng = g_rng * 1103515245U + 12345U;
		if (((g_rng >> 16) % 6U) == 0U) {
			g_temp += (int64_t)((g_rng >> 20) % 3U) - 1;
		}
		g_ts_ms += INTERVAL_MS + ((((g_rng >> 24) % 10U) == 0U) ? 1000U : 0U);

		s.ts_ms = g_ts_ms;
		s.value = g_temp;
		zdb_status_t st = zdb_ts_append_i64(ts, &s);

		if (st != ZDB_OK) {
			printk("append %u failed: %d\n", i, st);
			return -1;
		}
		printk("csv: %llu,%lld\n", (unsigned long long)s.ts_ms, (long long)s.value);
	}
	zdb_status_t st = zdb_ts_flush_sync(ts, K_SECONDS(5));

	if (st != ZDB_OK) {
		printk("flush failed: %d\n", st);
		return -1;
	}
	return 0;
}

int main(void)
{
	zdb_ts_t ts;
	zdb_ts_lits_export_result_t res;
	zdb_ts_window_t window = ZDB_TS_WINDOW_ALL;
	uint64_t mark;
	uint32_t messages = 0U;
	zdb_status_t st;

	/* Unix-epoch ms in UTC, values in 0.1 degC. */
	zdb_ts_lits_export_cfg_t cfg = {
		.value_format = LITS_FMT_INT_BASE10(-1),
		.time_unit = LITS_TIME_SECONDS(3),
		.time_zone = LITS_TZ_UNKNOWN,
		.include_name = true,
		.unit = "Cel",
		.file_framing = true,
		.block_buf = g_block,
		.block_size = FILE_BLOCK,
		.sink = file_sink,
	};

	if ((zdb_init(&g_db, &g_cfg) != ZDB_OK) || (zdb_ts_open(&g_db, STREAM, &ts) != ZDB_OK)) {
		printk("ts_lits_export: FAIL init\n");
		return 0;
	}

	if (record(&ts, FIRST_BATCH) != 0) {
		printk("ts_lits_export: FAIL record\n");
		return 0;
	}

	printk("--- file: %u samples, %u-byte blocks ---\n", FIRST_BATCH, FILE_BLOCK);
	st = zdb_ts_export_lits(&ts, window, &cfg, &res);
	if (st != ZDB_OK) {
		printk("ts_lits_export: FAIL export %d\n", st);
		return 0;
	}
	printk("file: %u samples, %u blocks, %u bytes (%u.%02u bytes/sample)\n", res.samples,
	       res.blocks, (unsigned int)res.bytes, (unsigned int)(res.bytes / res.samples),
	       (unsigned int)((res.bytes * 100U / res.samples) % 100U));

	/* Receiver has the file: everything up to last_ts_ms is consumed. */
	(void)zdb_ts_watermark_set(&ts, res.last_ts_ms);

	if (record(&ts, SECOND_BATCH) != 0) {
		printk("ts_lits_export: FAIL record\n");
		return 0;
	}

	(void)zdb_ts_watermark_get(&ts, &mark);
	window.from_ts_ms = mark + 1U;
	cfg.file_framing = false;
	cfg.repeat_metadata = true; /* any one message decodes alone */
	cfg.block_size = MESSAGE_BLOCK;
	cfg.sink = message_sink;
	cfg.user_ctx = &messages;

	printk("--- messages: samples after %llu, %u-byte blocks ---\n", (unsigned long long)mark,
	       MESSAGE_BLOCK);
	st = zdb_ts_export_lits(&ts, window, &cfg, &res);
	if ((st != ZDB_OK) || (res.samples != SECOND_BATCH)) {
		printk("ts_lits_export: FAIL incremental export %d (%u samples)\n", st,
		       res.samples);
		return 0;
	}
	(void)zdb_ts_watermark_set(&ts, res.last_ts_ms);
	printk("messages: %u samples, %u messages, %u bytes\n", res.samples, res.blocks,
	       (unsigned int)res.bytes);

	(void)zdb_ts_close(&ts);
	printk("ts_lits_export: PASS\n");
	return 0;
}
