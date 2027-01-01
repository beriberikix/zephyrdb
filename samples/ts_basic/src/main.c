#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "zephyrdb.h"

#if defined(CONFIG_ZDB_TS_BACKEND_FCB)
#include <zephyr/storage/flash_map.h>

BUILD_ASSERT(CONFIG_ZDB_TS_FCB_FLASH_AREA_ID == PARTITION_ID(storage_partition),
             "Set CONFIG_ZDB_TS_FCB_FLASH_AREA_ID to the ID of storage_partition");
#endif

static const zdb_cfg_t g_cfg = {
    .kv_backend_fs = NULL,
    .lfs_mount_point = CONFIG_ZDB_LFS_MOUNT_POINT,
    .work_q = &k_sys_work_q,
};

ZDB_DEFINE_STATIC(g_db, g_cfg);

int main(void)
{
#if !defined(CONFIG_ZDB_TS) || !(CONFIG_ZDB_TS)
    printk("TS sample: CONFIG_ZDB_TS is disabled for this board/config.\n");
    return 0;
#else
    zdb_status_t rc;
    zdb_ts_t stream;
    zdb_ts_sample_i64_t sample = {
        .ts_ms = (uint64_t)k_uptime_get(),
        .value = 100,
    };
    zdb_ts_window_t window = ZDB_TS_WINDOW_ALL;
#if defined(CONFIG_ZDB_TS_BACKEND_FCB)
    zdb_cursor_t cursor;
    unsigned int points = 0U;
#else
    zdb_ts_agg_result_t agg;
#endif

    rc = zdb_init(&g_db, &g_cfg);
    if (rc != ZDB_OK) {
        printk("TS sample: zdb_init failed rc=%d\n", (int)rc);
        return 1;
    }

    rc = zdb_ts_open(&g_db, "metrics", &stream);
    if (rc != ZDB_OK) {
        printk("TS sample: zdb_ts_open failed rc=%d (configure/mount filesystem at %s)\n",
               (int)rc, g_cfg.lfs_mount_point);
        (void)zdb_deinit(&g_db);
        return 0;
    }

    rc = zdb_ts_append_i64(&stream, &sample);
    if (rc != ZDB_OK) {
        printk("TS sample: append failed rc=%d\n", (int)rc);
        (void)zdb_ts_close(&stream);
        (void)zdb_deinit(&g_db);
        return 1;
    }

    rc = zdb_ts_flush_sync(&stream, K_SECONDS(2));
    if (rc != ZDB_OK) {
        printk("TS sample: flush failed rc=%d\n", (int)rc);
        (void)zdb_ts_close(&stream);
        (void)zdb_deinit(&g_db);
        return 1;
    }

#if defined(CONFIG_ZDB_TS_BACKEND_FCB)
    /* FCB has no aggregate queries, so walk the stream instead. */
    rc = zdb_ts_cursor_open(&stream, window, NULL, NULL, &cursor);
    if (rc == ZDB_OK) {
        while ((rc = zdb_ts_cursor_next_sample(&cursor, &sample)) == ZDB_OK) {
            points++;
        }
        (void)zdb_cursor_close(&cursor);
    }
    if (rc == ZDB_ERR_NOT_FOUND) {
        printk("TS sample PASS: last=%lld points=%u\n", (long long)sample.value, points);
    } else {
        printk("TS sample: reading the stream failed rc=%d\n", (int)rc);
    }
#else
    rc = zdb_ts_query_aggregate(&stream, window, ZDB_TS_AGG_AVG, &agg);
    if (rc == ZDB_OK) {
        printk("TS sample PASS: avg=%f points=%u\n", agg.value, agg.points);
    } else {
        printk("TS sample: aggregate query returned rc=%d\n", (int)rc);
    }
#endif

    (void)zdb_ts_close(&stream);
    (void)zdb_deinit(&g_db);
    return 0;
#endif
}
