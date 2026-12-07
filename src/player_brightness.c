#include "player_brightness.h"
#include <stddef.h>
#include "sqlite3.h"

bool player_store_brightness(const char *settings_path, uint8_t brightness) {
    sqlite3 *settings = NULL;
    sqlite3_stmt *update = NULL;
    /* V2.57 restores this row before its command queue accepts brightness updates. */
    const char *query =
        "UPDATE SYSCONFIG SET LIGHT_LEVEL=?1 WHERE ID=1 AND LIGHT_LEVEL IS NOT ?1";
    bool stored = sqlite3_open_v2(settings_path, &settings, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK &&
                  sqlite3_prepare_v2(settings, query, -1, &update, NULL) == SQLITE_OK &&
                  sqlite3_bind_int(update, 1, brightness) == SQLITE_OK &&
                  sqlite3_step(update) == SQLITE_DONE;
    sqlite3_finalize(update);
    sqlite3_close(settings);
    return stored;
}
