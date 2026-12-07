#include "player_brightness.h"
#include "test_runner.h"
#include "sqlite3.h"

#include <unistd.h>

static void test_player_boot_brightness(void) {
    char settings_path[] = "/tmp/dialos-player-brightness-XXXXXX";
    int descriptor = mkstemp(settings_path);
    TEST_ASSERT_TRUE(descriptor >= 0);
    close(descriptor);
    sqlite3 *settings = NULL;
    TEST_ASSERT_EQ_I32(SQLITE_OK, sqlite3_open(settings_path, &settings));
    TEST_ASSERT_FALSE(player_store_brightness(settings_path, 34u));
    TEST_ASSERT_EQ_I32(SQLITE_OK, sqlite3_exec(settings,
        "CREATE TABLE SYSCONFIG(ID INTEGER PRIMARY KEY, LIGHT_LEVEL INTEGER, VOLUME INTEGER);"
        "INSERT INTO SYSCONFIG VALUES(1,2,17),(2,3,18);", NULL, NULL, NULL));
    TEST_ASSERT_TRUE(player_store_brightness(settings_path, 34u));
    /* A second boot with the same target must not rewrite the stock settings row. */
    TEST_ASSERT_EQ_I32(SQLITE_OK, sqlite3_exec(settings,
        "CREATE TRIGGER forbid_redundant_update BEFORE UPDATE ON SYSCONFIG "
        "BEGIN SELECT RAISE(ABORT,'unexpected write'); END;", NULL, NULL, NULL));
    TEST_ASSERT_TRUE(player_store_brightness(settings_path, 34u));
    sqlite3_stmt *selection = NULL;
    TEST_ASSERT_EQ_I32(SQLITE_OK, sqlite3_prepare_v2(settings,
        "SELECT COUNT(*) FROM SYSCONFIG WHERE (ID=1 AND LIGHT_LEVEL=34 AND VOLUME=17)"
        " OR (ID=2 AND LIGHT_LEVEL=3 AND VOLUME=18);", -1, &selection, NULL));
    TEST_ASSERT_EQ_I32(SQLITE_ROW, sqlite3_step(selection));
    TEST_ASSERT_EQ_I32(2, sqlite3_column_int(selection, 0));
    sqlite3_finalize(selection);
    sqlite3_close(settings);
    unlink(settings_path);
    TEST_ASSERT_FALSE(player_store_brightness(settings_path, 34u));
    TEST_ASSERT_TRUE(access(settings_path, F_OK) != 0);
}

void run_player_brightness_tests(void) {
    RUN_TEST(test_player_boot_brightness);
}
