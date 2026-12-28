/*
 * Copyright (c) 2026 ZephyrDB contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * LiTS export of time-series streams. Compiled only when CONFIG_ZDB_LITS is
 * set; the gate lives in CMakeLists.txt. Built on the public cursor API, so
 * it works the same on every TS backend.
 */

#include "zephyrdb.h"

#include <errno.h>
#include <string.h>

#include <lits/lits.h>

/* Milliseconds per exported time unit, 0 for units LiTS can't take from ms. */
static uint64_t zdb_lits_ms_per_unit(uint8_t time_unit)
{
	switch (time_unit) {
	case LITS_TIME_SECONDS(0):
		return 1000U;
	case LITS_TIME_SECONDS(1):
		return 100U;
	case LITS_TIME_SECONDS(2):
		return 10U;
	case LITS_TIME_SECONDS(3):
		return 1U;
	case LITS_TIME_MINUTE:
		return 60ULL * 1000U;
	case LITS_TIME_HOUR:
		return 3600ULL * 1000U;
	case LITS_TIME_DAY:
		return 86400ULL * 1000U;
	case LITS_TIME_WEEK:
		return 7ULL * 86400ULL * 1000U;
	default:
		/* Finer than ms, or calendar units without a fixed length. */
		return 0U;
	}
}

static bool zdb_lits_is_int_format(uint8_t fmt)
{
	/* Scaled integers (base 2 / base 10), or plain U8..I64. */
	return ((fmt & 0xC0U) != 0U) || (fmt <= LITS_FMT_I64);
}

typedef struct {
	const zdb_ts_lits_export_cfg_t *cfg;
	zdb_ts_lits_export_result_t *res;
	bool magic_sent;
} zdb_lits_out_t;

static zdb_status_t zdb_lits_put(zdb_lits_out_t *out, const uint8_t *data, size_t len)
{
	zdb_status_t st = out->cfg->sink(data, len, out->cfg->user_ctx);

	if (st == ZDB_OK) {
		out->res->bytes += len;
	}
	return st;
}

/* Finish the encoder's block, deliver it, and ready the encoder for the next. */
static zdb_status_t zdb_lits_emit_block(zdb_lits_out_t *out, struct lits_encoder *enc)
{
	const zdb_ts_lits_export_cfg_t *cfg = out->cfg;
	size_t len = lits_encoder_finish(enc);
	zdb_status_t st = ZDB_OK;

	if (len == 0U) {
		lits_encoder_reset(enc);
		return ZDB_OK;
	}

	if (cfg->file_framing && !out->magic_sent) {
		st = zdb_lits_put(out, (const uint8_t *)LITS_MAGIC, LITS_MAGIC_LEN);
		if (st != ZDB_OK) {
			return st;
		}
		out->magic_sent = true;
	}

	st = zdb_lits_put(out, cfg->block_buf, len);
	if ((st == ZDB_OK) && cfg->file_framing) {
		uint8_t trailer[LITS_TRAILER_LEN];

		lits_block_trailer(cfg->block_buf, len, trailer);
		st = zdb_lits_put(out, trailer, sizeof(trailer));
	}
	if (st == ZDB_OK) {
		out->res->blocks++;
	}

	lits_encoder_reset(enc);
	return st;
}

static zdb_status_t zdb_lits_errno_to_status(int rc)
{
	switch (rc) {
	case -ENOMEM:
		return ZDB_ERR_NOMEM;
	case -ERANGE:
		return ZDB_ERR_UNSUPPORTED;
	case -EINVAL:
		return ZDB_ERR_INVAL;
	default:
		return ZDB_ERR_INTERNAL;
	}
}

zdb_status_t zdb_ts_export_lits(zdb_ts_t *ts, zdb_ts_window_t window,
				const zdb_ts_lits_export_cfg_t *cfg,
				zdb_ts_lits_export_result_t *out_result)
{
	zdb_ts_lits_export_result_t local_result;
	zdb_ts_lits_export_result_t *res = (out_result != NULL) ? out_result : &local_result;
	struct lits_extension metadata[2];
	struct lits_config lcfg;
	struct lits_channel channel_state[1];
	struct lits_encoder enc;
	zdb_lits_out_t out;
	zdb_cursor_t cursor;
	zdb_ts_sample_i64_t sample;
	zdb_status_t st;
	uint64_t ms_per_unit;
	bool have_first = false;
	int rc;

	memset(res, 0, sizeof(*res));

	if ((ts == NULL) || (cfg == NULL) || (cfg->block_buf == NULL) || (cfg->sink == NULL) ||
	    (cfg->block_size == 0U)) {
		return ZDB_ERR_INVAL;
	}

	ms_per_unit = zdb_lits_ms_per_unit(cfg->time_unit);
	if ((ms_per_unit == 0U) || !zdb_lits_is_int_format(cfg->value_format)) {
		return ZDB_ERR_INVAL;
	}

	memset(&lcfg, 0, sizeof(lcfg));
	lcfg.time_unit = cfg->time_unit;
	lcfg.time_zone = cfg->time_zone;
	lcfg.value_format = cfg->value_format;
	lcfg.channels = 1U;
	lcfg.repeat_metadata = cfg->repeat_metadata;
	lcfg.metadata = metadata;

	if (cfg->include_name && (ts->stream_name != NULL)) {
		metadata[lcfg.metadata_count++] = (struct lits_extension){
			.type = LITS_EXT_NAME,
			.value = (const uint8_t *)ts->stream_name,
			.len = strlen(ts->stream_name),
		};
	}
	if ((cfg->unit != NULL) && (cfg->unit[0] != '\0')) {
		metadata[lcfg.metadata_count++] = (struct lits_extension){
			.type = LITS_EXT_UNIT,
			.value = (const uint8_t *)cfg->unit,
			.len = strlen(cfg->unit),
		};
	}

	rc = lits_encoder_init(&enc, &lcfg, channel_state, cfg->block_buf, cfg->block_size);
	if (rc != 0) {
		return zdb_lits_errno_to_status(rc);
	}

	st = zdb_ts_cursor_open(ts, window, NULL, NULL, &cursor);
	if (st != ZDB_OK) {
		return st;
	}

	out.cfg = cfg;
	out.res = res;
	out.magic_sent = false;

	while (true) {
		struct lits_value value = {.missing = false, .i = 0};
		uint64_t t;

		st = zdb_ts_cursor_next_sample(&cursor, &sample);
		if (st == ZDB_ERR_NOT_FOUND) {
			st = ZDB_OK;
			break;
		}
		if (st != ZDB_OK) {
			break;
		}

		t = sample.ts_ms / ms_per_unit;
		value.i = sample.value;

		rc = lits_encoder_add(&enc, t, &value);
		if (rc == -ENOSPC || rc == -ETIME) {
			/* Block full, or the clock went backwards: start a new block. */
			st = zdb_lits_emit_block(&out, &enc);
			if (st != ZDB_OK) {
				break;
			}
			rc = lits_encoder_add(&enc, t, &value);
		}

		if (rc == -EALREADY) {
			/* Same exported timestamp as the previous sample. */
			res->samples_skipped++;
			res->last_ts_ms = sample.ts_ms;
			continue;
		}
		if (rc != 0) {
			st = zdb_lits_errno_to_status(rc);
			break;
		}

		if (!have_first) {
			res->first_ts_ms = sample.ts_ms;
			have_first = true;
		}
		res->last_ts_ms = sample.ts_ms;
		res->samples++;
	}

	(void)zdb_cursor_close(&cursor);

	if (st == ZDB_OK) {
		st = zdb_lits_emit_block(&out, &enc);
	}

	return st;
}
