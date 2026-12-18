/*
 * Copyright (c) 2026 ZephyrDB contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * `zdb ts lits`: dump a stream as a LiTS file in hex. Compiled only with
 * CONFIG_ZDB_SHELL and CONFIG_ZDB_LITS; the gate lives in CMakeLists.txt.
 *
 * Every "lits:" line is a slice of one .lits file, so the host can rebuild
 * it with:
 *
 *   grep '^lits: ' log | cut -d' ' -f2 | xxd -r -p > stream.lits
 *   lits-convert decode stream.lits
 */

#include "zephyrdb_shell.h"

#include <errno.h>

#include <lits/lits.h>

#define ZDB_SHELL_LITS_BLOCK_SIZE 256U

static uint8_t zdb_shell_lits_block[ZDB_SHELL_LITS_BLOCK_SIZE];

static zdb_status_t zdb_shell_lits_sink(const uint8_t *data, size_t len, void *user_ctx)
{
	zdb_shell_print_hex((const struct shell *)user_ctx, "lits", data, len);
	return ZDB_OK;
}

static int cmd_zdb_ts_lits(const struct shell *sh, size_t argc, char **argv)
{
	zdb_t *db;
	zdb_ts_t ts;
	zdb_ts_window_t window = ZDB_TS_WINDOW_ALL;
	zdb_ts_lits_export_result_t res;
	zdb_status_t st;
	int64_t exp10 = 0;
	int rc;

	rc = zdb_shell_lock(sh, &db);
	if (rc != 0) {
		return rc;
	}

	if ((argc >= 3U) &&
	    ((zdb_shell_parse_i64(argv[2], &exp10) != 0) || (exp10 < -32) || (exp10 > 31))) {
		rc = zdb_shell_bad_arg(sh, "exp10 (-32..31)", argv[2]);
		goto out;
	}
	if (argc == 4U) {
		rc = zdb_shell_bad_arg(sh, "window (needs from_ms and to_ms)", argv[3]);
		goto out;
	}
	if ((argc >= 5U) && ((zdb_shell_parse_u64(argv[3], &window.from_ts_ms) != 0) ||
			     (zdb_shell_parse_u64(argv[4], &window.to_ts_ms) != 0))) {
		rc = zdb_shell_bad_arg(sh, "window", argv[3]);
		goto out;
	}

	const zdb_ts_lits_export_cfg_t cfg = {
		.value_format =
			(exp10 == 0) ? LITS_FMT_I64 : LITS_FMT_INT_BASE10((int8_t)exp10),
		.time_unit = LITS_TIME_SECONDS(3),
		.time_zone = LITS_TZ_UNKNOWN,
		.include_name = true,
		.file_framing = true,
		.block_buf = zdb_shell_lits_block,
		.block_size = sizeof(zdb_shell_lits_block),
		.sink = zdb_shell_lits_sink,
		.user_ctx = (void *)sh,
	};

	st = zdb_ts_open(db, argv[1], &ts);
	if (st != ZDB_OK) {
		rc = zdb_shell_fail(sh, "ts open", st);
		goto out;
	}

	shell_print(sh, "stream: %s", argv[1]);
	st = zdb_ts_export_lits(&ts, window, &cfg, &res);
	(void)zdb_ts_close(&ts);
	if (st != ZDB_OK) {
		rc = zdb_shell_fail(sh, "ts lits", st);
		goto out;
	}

	shell_print(sh, "samples: %u", res.samples);
	shell_print(sh, "skipped: %u", res.samples_skipped);
	shell_print(sh, "blocks: %u", res.blocks);
	shell_print(sh, "bytes: %u", (unsigned int)res.bytes);
	if (res.samples > 0U) {
		shell_print(sh, "last_ts_ms: %llu", (unsigned long long)res.last_ts_ms);
	}

out:
	zdb_shell_unlock();
	return rc;
}

#define ZDB_HELP_TS_LITS                                                                           \
	SHELL_HELP("Dump samples as a LiTS file in hex (decode with lits-convert). "               \
		   "exp10 scales stored integers, e.g. -1 for tenths.",                            \
		   "<stream> [exp10] [from_ms to_ms]")

SHELL_SUBCMD_ADD((zdb, ts), lits, NULL, ZDB_HELP_TS_LITS, cmd_zdb_ts_lits, 2, 3);
