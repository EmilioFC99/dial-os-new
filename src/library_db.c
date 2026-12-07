#include "library_db.h"
#include "worker_clock.h"
#include "crash_context.h"

#include "sqlite3.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FAT32_MTIME_TOLERANCE_SECONDS 2ll
#define MONTHS_PER_YEAR 12u
#define TWO_DIGIT_YEAR_MODULUS 100
#define SEEK_YEAR_THRESHOLD_MONTHS 12u
#define SEEK_MIN_GROUPS 2u
#define UNORDERED_TRACK_NUMBER 9999u
#define SORT_KEY_BYTES 128u
#define GENRE_TOKEN_BYTES 64u
#define SQL_STATEMENT_BYTES 1024u
static _Thread_local sqlite3_stmt *diagnostic_cached_statement;
static _Thread_local uint32_t diagnostic_cached_query_id;

/* Hash SQL templates once per prepare/exec/cache miss; bound values never enter the ID. */
static uint32_t diagnostic_query_identifier(const char *query_template) {
    uint32_t query_hash = 2166136261u;
    if (query_template == NULL) {
        return 0u;
    }
    for (const unsigned char *query_character = (const unsigned char *)query_template;
         *query_character != '\0'; query_character++) {
        query_hash = (query_hash ^ *query_character) * 16777619u;
    }
    query_hash &= CRASH_QUERY_ID_MASK;
    return query_hash == 0u ? 1u : query_hash;
}

static int diagnostic_sqlite_prepare_v2(uint32_t operation_id, sqlite3 *database_handle,
                                        const char *query_template, int query_bytes,
                                        sqlite3_stmt **statement_out, const char **tail_out) {
    uint32_t query_id = diagnostic_query_identifier(query_template);
    struct crash_context_marker previous_marker =
        crash_context_enter(operation_id, query_id);
    int status = sqlite3_prepare_v2(database_handle, query_template, query_bytes, statement_out,
                                    tail_out);
    if (status == SQLITE_OK && statement_out != NULL) {
        diagnostic_cached_statement = *statement_out;
        diagnostic_cached_query_id = query_id;
    }
    crash_context_restore(previous_marker);
    return status;
}

static int diagnostic_sqlite_step(uint32_t operation_id, sqlite3_stmt *statement) {
    uint32_t query_id = 0u;
    if (statement != NULL) {
        if (diagnostic_cached_statement == statement) {
            query_id = diagnostic_cached_query_id;
        } else {
            query_id = diagnostic_query_identifier(sqlite3_sql(statement));
            diagnostic_cached_statement = statement;
            diagnostic_cached_query_id = query_id;
        }
    }
    struct crash_context_marker previous_marker =
        crash_context_enter(operation_id, query_id);
    int status = sqlite3_step(statement);
    crash_context_restore(previous_marker);
    return status;
}

static int diagnostic_sqlite_finalize(uint32_t operation_id, sqlite3_stmt *statement) {
    uint32_t query_id = 0u;
    if (diagnostic_cached_statement == statement) {
        query_id = diagnostic_cached_query_id;
        diagnostic_cached_statement = NULL;
        diagnostic_cached_query_id = 0u;
    } else if (statement != NULL) {
        query_id = diagnostic_query_identifier(sqlite3_sql(statement));
    }
    struct crash_context_marker previous_marker =
        crash_context_enter(operation_id, query_id);
    int status = sqlite3_finalize(statement);
    crash_context_restore(previous_marker);
    return status;
}

static int diagnostic_sqlite_exec(uint32_t operation_id, sqlite3 *database_handle,
                                  const char *query_batch,
                                  int (*callback)(void *, int, char **, char **),
                                  void *callback_context, char **error_message) {
    uint32_t query_id = diagnostic_query_identifier(query_batch);
    struct crash_context_marker previous_marker =
        crash_context_enter(operation_id, query_id);
    int status = sqlite3_exec(database_handle, query_batch, callback, callback_context,
                              error_message);
    crash_context_restore(previous_marker);
    return status;
}

#define sqlite3_prepare_v2(database_handle, query_template, query_bytes, statement_out, tail_out) \
    diagnostic_sqlite_prepare_v2(__LINE__, database_handle, query_template, query_bytes, \
                                 statement_out, tail_out)
#define sqlite3_step(statement) diagnostic_sqlite_step(__LINE__, statement)
#define sqlite3_finalize(statement) diagnostic_sqlite_finalize(__LINE__, statement)
#define sqlite3_exec(database_handle, query_batch, callback, callback_context, error_message) \
    diagnostic_sqlite_exec(__LINE__, database_handle, query_batch, callback, callback_context, \
                           error_message)

static char ascii_tolower_char(char character) {
    if (character >= 'A' && character <= 'Z') {
        return (char)(character + ('a' - 'A'));
    }
    return character;
}

FILE *library_fopen_readonly_noatime(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return NULL;
    }
    int descriptor = -1;
#if defined(O_NOATIME)
    descriptor = open(path, O_RDONLY | O_NOATIME);
    if (descriptor < 0 && (errno == EPERM || errno == EINVAL)) {
        descriptor = open(path, O_RDONLY);
    }
#else
    descriptor = open(path, O_RDONLY);
#endif
    if (descriptor < 0) {
        return NULL;
    }
    FILE *stream = fdopen(descriptor, "rb");
    if (stream == NULL) {
        (void)close(descriptor);
        return NULL;
    }
    return stream;
}

uint64_t library_fnv1a_64(const char *text) {
    uint64_t hash = 14695981039346656037ull;
    if (text == NULL) {
        return hash;
    }
    for (size_t index = 0u; text[index] != '\0'; index++) {
        hash ^= (uint8_t)text[index];
        hash *= 1099511628211ull;
    }
    return hash;
}

int32_t library_compare_ascii_casefold(const char *first, const char *second) {
    const char *left = (first != NULL) ? first : "";
    const char *right = (second != NULL) ? second : "";
    size_t index = 0u;
    while (left[index] != '\0' && right[index] != '\0') {
        char left_char = ascii_tolower_char(left[index]);
        char right_char = ascii_tolower_char(right[index]);
        if (left_char != right_char) {
            return (unsigned char)left_char < (unsigned char)right_char ? -1 : 1;
        }
        index++;
    }
    if (left[index] != right[index]) {
        return left[index] == '\0' ? -1 : 1;
    }
    return 0;
}

const char *library_sort_mode_toast_label(enum library_sort_mode mode) {
    switch (mode) {
        case LIBRARY_SORT_ALPHABETICAL:
            return "A\xE2\x80\x93Z";
        case LIBRARY_SORT_REVERSE_ALPHABETICAL:
            return "Z\xE2\x80\x93" "A";
        case LIBRARY_SORT_LIKED_FIRST:
            return "LIKED FIRST";
        case LIBRARY_SORT_RECENT:
            return "MOST RECENT";
        case LIBRARY_SORT_OLDEST:
            return "OLDEST FIRST";
        default:
            return "A\xE2\x80\x93Z";
    }
}

static void copy_text_bounded(char *destination, size_t capacity, const char *source) {
    if (capacity == 0u) {
        return;
    }
    if (source == NULL) {
        destination[0] = '\0';
        return;
    }
    size_t length = strlen(source);
    if (length >= capacity) {
        length = capacity - 1u;
    }
    memcpy(destination, source, length);
    destination[length] = '\0';
}

static void build_sort_key(const char *source, char *destination, size_t capacity) {
    if (capacity == 0u) {
        return;
    }
    if (source == NULL) {
        destination[0] = '\0';
        return;
    }
    size_t start = 0u;
    while (source[start] != '\0' && isspace((unsigned char)source[start])) {
        start++;
    }
    size_t out_index = 0u;
    while (source[start] != '\0' && out_index + 1u < capacity) {
        char character = source[start++];
        if (character >= 'A' && character <= 'Z') {
            character = (char)(character + ('a' - 'A'));
        }
        destination[out_index++] = character;
    }
    while (out_index > 0u && isspace((unsigned char)destination[out_index - 1u])) {
        out_index--;
    }
    destination[out_index] = '\0';
}

static void trim_whitespace(char *text) {
    if (text == NULL) {
        return;
    }
    size_t length = strlen(text);
    while (length > 0u && isspace((unsigned char)text[length - 1u])) {
        text[--length] = '\0';
    }
    size_t start = 0u;
    while (text[start] != '\0' && isspace((unsigned char)text[start])) {
        start++;
    }
    if (start > 0u) {
        memmove(text, text + start, length - start + 1u);
    }
}

static uint64_t hash_two_part_uid(const char *prefix, const char *first, const char *second) {
    char seed[384];
    char first_lower[160];
    char second_lower[160];
    build_sort_key(first, first_lower, sizeof(first_lower));
    if (second != NULL) {
        build_sort_key(second, second_lower, sizeof(second_lower));
        snprintf(seed, sizeof(seed), "%s:%s|%s", prefix, first_lower, second_lower);
    } else {
        snprintf(seed, sizeof(seed), "%s:%s", prefix, first_lower);
    }
    return library_fnv1a_64(seed);
}

static bool execute_sql_at_site(uint32_t operation_id, sqlite3 *handle,
                                const char *query_batch) {
    return diagnostic_sqlite_exec(operation_id, handle, query_batch, NULL, NULL, NULL) ==
           SQLITE_OK;
}

#define execute_sql(handle, query_batch) execute_sql_at_site(__LINE__, handle, query_batch)

static bool configure_pragmas(sqlite3 *handle) {
    char pragma_cache[64];
    snprintf(pragma_cache, sizeof(pragma_cache), "PRAGMA cache_size = -%d;",
             LIBRARY_DB_PAGE_CACHE_KIBIBYTES);
    if (!execute_sql(handle, "PRAGMA journal_mode = DELETE;") ||
        !execute_sql(handle, pragma_cache) ||
        !execute_sql(handle, "PRAGMA temp_store = MEMORY;") ||
        !execute_sql(handle, "PRAGMA foreign_keys = ON;")) {
        return false;
    }
    sqlite3_busy_timeout(handle, LIBRARY_DB_BUSY_TIMEOUT_MS);
    return true;
}


static bool verify_quick_check(sqlite3 *handle) {
    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(handle, "PRAGMA quick_check(1);", -1, &statement, NULL) != SQLITE_OK) {
        return false;
    }
    bool ok = false;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        const unsigned char *result = sqlite3_column_text(statement, 0);
        ok = (result != NULL && strcmp((const char *)result, "ok") == 0);
    }
    sqlite3_finalize(statement);
    return ok;
}

static bool create_schema(sqlite3 *handle) {
    static const char *const SCHEMA_SQL =
        "CREATE TABLE IF NOT EXISTS meta ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS artists ("
        "  id INTEGER PRIMARY KEY,"
        "  artist_uid INTEGER UNIQUE NOT NULL,"
        "  name TEXT NOT NULL,"
        "  name_sort TEXT NOT NULL,"
        "  album_count INTEGER NOT NULL DEFAULT 0,"
        "  track_count INTEGER NOT NULL DEFAULT 0,"
        "  added_at_seconds INTEGER NOT NULL DEFAULT 0,"
        "  is_favorite INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_artists_name ON artists(name_sort);"
        "CREATE INDEX IF NOT EXISTS idx_artists_liked ON artists(is_favorite DESC, name_sort);"
        "CREATE INDEX IF NOT EXISTS idx_artists_recent ON artists(added_at_seconds DESC, name_sort);"
        "CREATE TABLE IF NOT EXISTS albums ("
        "  id INTEGER PRIMARY KEY,"
        "  album_uid INTEGER UNIQUE NOT NULL,"
        "  artist_id INTEGER NOT NULL REFERENCES artists(id),"
        "  title TEXT NOT NULL,"
        "  title_sort TEXT NOT NULL,"
        "  artist_name TEXT NOT NULL,"
        "  genre_name TEXT NOT NULL,"
        "  year INTEGER NOT NULL DEFAULT 0,"
        "  motif_id INTEGER NOT NULL DEFAULT 0,"
        "  track_count INTEGER NOT NULL DEFAULT 0,"
        "  added_at_seconds INTEGER NOT NULL DEFAULT 0,"
        "  is_favorite INTEGER NOT NULL DEFAULT 0,"
        "  cover_source_kind INTEGER NOT NULL DEFAULT 0,"
        "  cover_path TEXT,"
        "  cover_data_offset INTEGER NOT NULL DEFAULT 0,"
        "  cover_data_length INTEGER NOT NULL DEFAULT 0,"
        "  cover_source_mtime INTEGER NOT NULL DEFAULT 0,"
        "  cover_source_size INTEGER NOT NULL DEFAULT 0,"
        "  cover_cache_status INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_albums_title ON albums(title_sort);"
        "CREATE INDEX IF NOT EXISTS idx_albums_artist ON albums(artist_id, title_sort);"
        "CREATE INDEX IF NOT EXISTS idx_albums_liked ON albums(is_favorite DESC, title_sort);"
        "CREATE INDEX IF NOT EXISTS idx_albums_recent ON albums(added_at_seconds DESC, title_sort);"
        "CREATE INDEX IF NOT EXISTS idx_albums_cover_status ON albums(cover_cache_status);"
        "CREATE TABLE IF NOT EXISTS tracks ("
        "  id INTEGER PRIMARY KEY,"
        "  path TEXT UNIQUE NOT NULL,"
        "  audio_fingerprint INTEGER NOT NULL,"
        "  file_size_bytes INTEGER NOT NULL,"
        "  mtime_seconds INTEGER NOT NULL,"
        "  format_kind INTEGER NOT NULL,"
        "  title TEXT NOT NULL,"
        "  title_sort TEXT NOT NULL,"
        "  artist_name TEXT NOT NULL,"
        "  album_id INTEGER NOT NULL REFERENCES albums(id),"
        "  artist_id INTEGER NOT NULL REFERENCES artists(id),"
        "  genre_raw TEXT NOT NULL,"
        "  disc_number INTEGER NOT NULL DEFAULT 1,"
        "  track_number INTEGER NOT NULL DEFAULT 0,"
        "  duration_seconds INTEGER NOT NULL DEFAULT 0,"
        "  added_at_seconds INTEGER NOT NULL DEFAULT 0,"
        "  is_favorite INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_tracks_fp ON tracks(audio_fingerprint);"
        "CREATE INDEX IF NOT EXISTS idx_tracks_stat ON tracks(file_size_bytes, mtime_seconds);"
        "CREATE INDEX IF NOT EXISTS idx_tracks_title ON tracks(title_sort);"
        "CREATE INDEX IF NOT EXISTS idx_tracks_album ON tracks(album_id, disc_number, track_number, title_sort);"
        "CREATE INDEX IF NOT EXISTS idx_tracks_artist ON tracks(artist_id, title_sort);"
        "CREATE INDEX IF NOT EXISTS idx_tracks_fav ON tracks(is_favorite, title_sort);"
        "CREATE TABLE IF NOT EXISTS genres ("
        "  id INTEGER PRIMARY KEY,"
        "  genre_uid INTEGER UNIQUE NOT NULL,"
        "  name TEXT NOT NULL,"
        "  name_sort TEXT NOT NULL,"
        "  track_count INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_genres_name ON genres(name_sort);"
        "CREATE TABLE IF NOT EXISTS track_genres ("
        "  track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,"
        "  genre_id INTEGER NOT NULL REFERENCES genres(id) ON DELETE CASCADE,"
        "  PRIMARY KEY (track_id, genre_id)"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_track_genres_genre ON track_genres(genre_id, track_id);"
        "CREATE TABLE IF NOT EXISTS playlists ("
        "  id INTEGER PRIMARY KEY,"
        "  playlist_uid INTEGER UNIQUE NOT NULL,"
        "  name TEXT NOT NULL,"
        "  name_sort TEXT NOT NULL,"
        "  source_m3u TEXT,"
        "  added_at_seconds INTEGER NOT NULL DEFAULT 0,"
        "  sort_mode INTEGER NOT NULL DEFAULT 4,"
        "  is_customized INTEGER NOT NULL DEFAULT 0,"
        "  is_dismissed INTEGER NOT NULL DEFAULT 0,"
        "  track_count INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_playlists_name ON playlists(is_dismissed, name_sort);"
        "CREATE TABLE IF NOT EXISTS playlist_tracks ("
        "  playlist_id INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,"
        "  position INTEGER NOT NULL,"
        "  track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,"
        "  PRIMARY KEY (playlist_id, position)"
        ");"
        "CREATE TABLE IF NOT EXISTS m3u_files ("
        "  path TEXT PRIMARY KEY,"
        "  mtime_seconds INTEGER NOT NULL,"
        "  file_size_bytes INTEGER NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS playback_queue ("
        "  slot INTEGER PRIMARY KEY,"
        "  track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_playback_queue_track ON playback_queue(track_id);";
    if (!execute_sql(handle, SCHEMA_SQL)) {
        return false;
    }
    char version_sql[128];
    snprintf(version_sql, sizeof(version_sql),
             "INSERT OR IGNORE INTO meta(key, value) VALUES('schema_version', '%d');",
             LIBRARY_DB_SCHEMA_VERSION);
    return execute_sql(handle, version_sql);
}

static bool get_meta_value(sqlite3 *handle, const char *key, char *value_out, size_t capacity) {
    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(handle, "SELECT value FROM meta WHERE key = ?1;", -1, &statement,
                           NULL) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(statement, 1, key, -1, SQLITE_STATIC);
    bool found = false;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        const unsigned char *text = sqlite3_column_text(statement, 0);
        if (text != NULL) {
            copy_text_bounded(value_out, capacity, (const char *)text);
            found = true;
        }
    }
    sqlite3_finalize(statement);
    return found;
}

static bool set_meta_value(sqlite3 *handle, const char *key, const char *value) {
    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(handle,
                           "INSERT INTO meta(key, value) VALUES(?1, ?2) "
                           "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
                           -1, &statement, NULL) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(statement, 1, key, -1, SQLITE_STATIC);
    sqlite3_bind_text(statement, 2, value, -1, SQLITE_STATIC);
    bool ok = (sqlite3_step(statement) == SQLITE_DONE);
    sqlite3_finalize(statement);
    return ok;
}

static bool schema_version_matches_or_empty(sqlite3 *handle) {
    sqlite3_stmt *table_stmt = NULL;
    bool has_meta = false;
    if (sqlite3_prepare_v2(handle,
                           "SELECT 1 FROM sqlite_master WHERE type='table' AND name='meta' LIMIT 1;",
                           -1, &table_stmt, NULL) == SQLITE_OK) {
        has_meta = (sqlite3_step(table_stmt) == SQLITE_ROW);
        sqlite3_finalize(table_stmt);
    }
    if (!has_meta) {
        return true;
    }
    char version_text[32];
    if (!get_meta_value(handle, "schema_version", version_text, sizeof(version_text))) {
        return true;
    }
    return atoi(version_text) == LIBRARY_DB_SCHEMA_VERSION;
}

static sqlite3 *open_and_init_handle(const char *database_path, uint64_t *integrity_check_ns) {
    sqlite3 *handle = NULL;
    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
    if (sqlite3_open_v2(database_path, &handle, flags, NULL) != SQLITE_OK) {
        if (handle != NULL) {
            sqlite3_close(handle);
        }
        return NULL;
    }
    if (!configure_pragmas(handle)) {
        sqlite3_close(handle);
        return NULL;
    }
    uint64_t check_start_ns = worker_monotonic_ns();
    bool integrity_ok = verify_quick_check(handle);
    *integrity_check_ns += worker_monotonic_ns() - check_start_ns;
    if (!integrity_ok ||
        !schema_version_matches_or_empty(handle) || !create_schema(handle)) {
        sqlite3_close(handle);
        return NULL;
    }
    return handle;
}

bool library_db_open(struct library_db *database, const char *directory_path) {
    if (database == NULL || directory_path == NULL || directory_path[0] == '\0') {
        return false;
    }
    memset(database, 0, sizeof(*database));

    pthread_mutexattr_t attributes;
    pthread_mutexattr_init(&attributes);
    pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&database->mutex, &attributes);
    pthread_mutexattr_destroy(&attributes);

    copy_text_bounded(database->directory_path, sizeof(database->directory_path), directory_path);
    if (mkdir(directory_path, 0755) != 0 && errno != EEXIST) {
        pthread_mutex_destroy(&database->mutex);
        return false;
    }

    char database_path[LIBRARY_DB_PATH_BYTES + 32u];
    snprintf(database_path, sizeof(database_path), "%s/%s", directory_path, LIBRARY_DB_FILE_NAME);
    sqlite3 *handle = open_and_init_handle(database_path, &database->integrity_check_ns);
    if (handle == NULL) {
        /* Corrupt or unreadable DB: quarantine so user never gets stuck on boot. */
        char corrupt_path[LIBRARY_DB_PATH_BYTES + 32u];
        snprintf(corrupt_path, sizeof(corrupt_path), "%s/%s", directory_path,
                 LIBRARY_DB_CORRUPT_FILE_NAME);
        (void)rename(database_path, corrupt_path);
        handle = open_and_init_handle(database_path, &database->integrity_check_ns);
    }
    if (handle == NULL) {
        pthread_mutex_destroy(&database->mutex);
        return false;
    }
    database->handle = handle;
    return true;
}

void library_db_close(struct library_db *database) {
    if (database == NULL) {
        return;
    }
    if (database->handle != NULL) {
        sqlite3_close(database->handle);
        database->handle = NULL;
    }
    pthread_mutex_destroy(&database->mutex);
    memset(database, 0, sizeof(*database));
}

bool library_db_begin(struct library_db *database) {
    if (database == NULL || database->handle == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    bool ok = execute_sql(database->handle, "BEGIN IMMEDIATE;");
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_commit(struct library_db *database) {
    if (database == NULL || database->handle == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    bool ok = execute_sql(database->handle, "COMMIT;");
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

void library_db_rollback(struct library_db *database) {
    if (database == NULL || database->handle == NULL) {
        return;
    }
    pthread_mutex_lock(&database->mutex);
    (void)execute_sql(database->handle, "ROLLBACK;");
    pthread_mutex_unlock(&database->mutex);
}

static bool find_or_create_artist(sqlite3 *handle, const char *artist_name, int64_t *artist_id_out) {
    uint64_t artist_uid = hash_two_part_uid("artist", artist_name, NULL);
    char name_sort[SORT_KEY_BYTES];
    build_sort_key(artist_name, name_sort, sizeof(name_sort));

    sqlite3_stmt *select_stmt = NULL;
    if (sqlite3_prepare_v2(handle, "SELECT id FROM artists WHERE artist_uid = ?1;", -1,
                           &select_stmt, NULL) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(select_stmt, 1, (sqlite3_int64)artist_uid);
    if (sqlite3_step(select_stmt) == SQLITE_ROW) {
        *artist_id_out = sqlite3_column_int64(select_stmt, 0);
        sqlite3_finalize(select_stmt);
        return true;
    }
    sqlite3_finalize(select_stmt);

    sqlite3_stmt *insert_stmt = NULL;
    if (sqlite3_prepare_v2(handle,
                           "INSERT INTO artists(artist_uid, name, name_sort) VALUES(?1, ?2, ?3);",
                           -1, &insert_stmt, NULL) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(insert_stmt, 1, (sqlite3_int64)artist_uid);
    sqlite3_bind_text(insert_stmt, 2, artist_name, -1, SQLITE_STATIC);
    sqlite3_bind_text(insert_stmt, 3, name_sort, -1, SQLITE_STATIC);
    bool ok = (sqlite3_step(insert_stmt) == SQLITE_DONE);
    sqlite3_finalize(insert_stmt);
    if (ok) {
        *artist_id_out = sqlite3_last_insert_rowid(handle);
    }
    return ok;
}

static bool find_or_create_album(sqlite3 *handle, const struct library_db_track_input *input,
                                 const char *album_title, const char *album_artist,
                                 int64_t artist_id, const char *primary_genre,
                                 int64_t *album_id_out) {
    uint64_t album_uid = hash_two_part_uid("album", album_artist, album_title);
    char title_sort[SORT_KEY_BYTES];
    build_sort_key(album_title, title_sort, sizeof(title_sort));

    sqlite3_stmt *select_stmt = NULL;
    if (sqlite3_prepare_v2(
            handle,
            "SELECT id, year, cover_source_kind, COALESCE(cover_path, ''), cover_data_offset, "
            "cover_data_length, cover_source_mtime, cover_source_size, cover_cache_status "
            "FROM albums WHERE album_uid = ?1;",
            -1, &select_stmt, NULL) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(select_stmt, 1, (sqlite3_int64)album_uid);
    if (sqlite3_step(select_stmt) == SQLITE_ROW) {
        int64_t album_id = sqlite3_column_int64(select_stmt, 0);
        uint16_t current_year = (uint16_t)sqlite3_column_int(select_stmt, 1);
        uint8_t current_kind = (uint8_t)sqlite3_column_int(select_stmt, 2);
        const char *current_path = (const char *)sqlite3_column_text(select_stmt, 3);
        uint32_t current_offset = (uint32_t)sqlite3_column_int64(select_stmt, 4);
        uint32_t current_length = (uint32_t)sqlite3_column_int64(select_stmt, 5);
        int64_t current_mtime = sqlite3_column_int64(select_stmt, 6);
        uint64_t current_size = (uint64_t)sqlite3_column_int64(select_stmt, 7);

        bool should_update_cover = false;
        if (input->cover_source_kind != LIBRARY_COVER_NONE && input->cover_path != NULL &&
            (current_kind == LIBRARY_COVER_NONE ||
             (input->cover_source_kind == LIBRARY_COVER_SIDECAR &&
              current_kind != LIBRARY_COVER_SIDECAR))) {
            should_update_cover = true;
        } else if (input->cover_source_kind != LIBRARY_COVER_NONE &&
                   input->cover_source_kind == current_kind && input->cover_path != NULL &&
                   current_path != NULL && strcmp(current_path, input->cover_path) == 0 &&
                   (current_offset != input->cover_data_offset ||
                    current_length != input->cover_data_length ||
                    current_size != input->cover_source_size ||
                    llabs(current_mtime - input->cover_source_mtime) >
                        FAT32_MTIME_TOLERANCE_SECONDS)) {
            should_update_cover = true;
        }
        bool update_year = (current_year == 0u && input->year != 0u);
        sqlite3_finalize(select_stmt);

        if (should_update_cover) {
            sqlite3_stmt *update_stmt = NULL;
            if (sqlite3_prepare_v2(
                    handle,
                    "UPDATE albums SET cover_source_kind = ?1, cover_path = ?2, "
                    "cover_data_offset = ?3, cover_data_length = ?4, cover_source_mtime = ?5, "
                    "cover_source_size = ?6, cover_cache_status = ?7 WHERE id = ?8;",
                    -1, &update_stmt, NULL) != SQLITE_OK) {
                return false;
            }
            sqlite3_bind_int(update_stmt, 1, input->cover_source_kind);
            sqlite3_bind_text(update_stmt, 2, input->cover_path, -1, SQLITE_STATIC);
            sqlite3_bind_int64(update_stmt, 3, (sqlite3_int64)input->cover_data_offset);
            sqlite3_bind_int64(update_stmt, 4, (sqlite3_int64)input->cover_data_length);
            sqlite3_bind_int64(update_stmt, 5, input->cover_source_mtime);
            sqlite3_bind_int64(update_stmt, 6, (sqlite3_int64)input->cover_source_size);
            sqlite3_bind_int(update_stmt, 7, LIBRARY_DB_COVER_PENDING);
            sqlite3_bind_int64(update_stmt, 8, album_id);
            (void)sqlite3_step(update_stmt);
            sqlite3_finalize(update_stmt);
        }
        if (update_year) {
            sqlite3_stmt *year_stmt = NULL;
            if (sqlite3_prepare_v2(handle, "UPDATE albums SET year = ?1 WHERE id = ?2;", -1,
                                   &year_stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int(year_stmt, 1, input->year);
                sqlite3_bind_int64(year_stmt, 2, album_id);
                (void)sqlite3_step(year_stmt);
                sqlite3_finalize(year_stmt);
            }
        }
        *album_id_out = album_id;
        return true;
    }
    sqlite3_finalize(select_stmt);

    enum library_db_cover_status initial_status =
        (input->cover_source_kind != LIBRARY_COVER_NONE && input->cover_path != NULL)
            ? LIBRARY_DB_COVER_PENDING
            : LIBRARY_DB_COVER_NONE;

    sqlite3_stmt *insert_stmt = NULL;
    if (sqlite3_prepare_v2(
            handle,
            "INSERT INTO albums(album_uid, artist_id, title, title_sort, artist_name, "
            "genre_name, year, cover_source_kind, cover_path, cover_data_offset, "
            "cover_data_length, cover_source_mtime, cover_source_size, cover_cache_status) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14);",
            -1, &insert_stmt, NULL) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(insert_stmt, 1, (sqlite3_int64)album_uid);
    sqlite3_bind_int64(insert_stmt, 2, artist_id);
    sqlite3_bind_text(insert_stmt, 3, album_title, -1, SQLITE_STATIC);
    sqlite3_bind_text(insert_stmt, 4, title_sort, -1, SQLITE_STATIC);
    sqlite3_bind_text(insert_stmt, 5, album_artist, -1, SQLITE_STATIC);
    sqlite3_bind_text(insert_stmt, 6, primary_genre, -1, SQLITE_STATIC);
    sqlite3_bind_int(insert_stmt, 7, input->year);
    sqlite3_bind_int(insert_stmt, 8, input->cover_source_kind);
    if (input->cover_source_kind != LIBRARY_COVER_NONE && input->cover_path != NULL) {
        sqlite3_bind_text(insert_stmt, 9, input->cover_path, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(insert_stmt, 9);
    }
    sqlite3_bind_int64(insert_stmt, 10, (sqlite3_int64)input->cover_data_offset);
    sqlite3_bind_int64(insert_stmt, 11, (sqlite3_int64)input->cover_data_length);
    sqlite3_bind_int64(insert_stmt, 12, input->cover_source_mtime);
    sqlite3_bind_int64(insert_stmt, 13, (sqlite3_int64)input->cover_source_size);
    sqlite3_bind_int(insert_stmt, 14, initial_status);
    bool ok = (sqlite3_step(insert_stmt) == SQLITE_DONE);
    sqlite3_finalize(insert_stmt);
    if (ok) {
        *album_id_out = sqlite3_last_insert_rowid(handle);
    }
    return ok;
}

static bool link_track_genres(sqlite3 *handle, int64_t track_id, const char *genre_raw) {
    sqlite3_stmt *clear_stmt = NULL;
    if (sqlite3_prepare_v2(handle, "DELETE FROM track_genres WHERE track_id = ?1;", -1,
                           &clear_stmt, NULL) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(clear_stmt, 1, track_id);
    (void)sqlite3_step(clear_stmt);
    sqlite3_finalize(clear_stmt);

    char raw_copy[192];
    copy_text_bounded(raw_copy, sizeof(raw_copy), genre_raw);
    char *cursor = raw_copy;
    uint32_t linked = 0u;
    while (*cursor != '\0' && linked < LIBRARY_DB_MAX_GENRES_PER_TRACK) {
        char *separator = cursor;
        while (*separator != '\0' && *separator != ';' && *separator != ',' &&
               *separator != '/' && *separator != '|') {
            separator++;
        }
        char saved = *separator;
        *separator = '\0';
        char token[GENRE_TOKEN_BYTES];
        copy_text_bounded(token, sizeof(token), cursor);
        trim_whitespace(token);

        if (token[0] != '\0') {
            uint64_t genre_uid = hash_two_part_uid("genre", token, NULL);
            char name_sort[SORT_KEY_BYTES];
            build_sort_key(token, name_sort, sizeof(name_sort));

            sqlite3_stmt *upsert_genre = NULL;
            if (sqlite3_prepare_v2(
                    handle,
                    "INSERT OR IGNORE INTO genres(genre_uid, name, name_sort) VALUES(?1, ?2, ?3);",
                    -1, &upsert_genre, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(upsert_genre, 1, (sqlite3_int64)genre_uid);
                sqlite3_bind_text(upsert_genre, 2, token, -1, SQLITE_STATIC);
                sqlite3_bind_text(upsert_genre, 3, name_sort, -1, SQLITE_STATIC);
                (void)sqlite3_step(upsert_genre);
                sqlite3_finalize(upsert_genre);
            }

            sqlite3_stmt *link_stmt = NULL;
            if (sqlite3_prepare_v2(
                    handle,
                    "INSERT OR IGNORE INTO track_genres(track_id, genre_id) "
                    "SELECT ?1, id FROM genres WHERE genre_uid = ?2;",
                    -1, &link_stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(link_stmt, 1, track_id);
                sqlite3_bind_int64(link_stmt, 2, (sqlite3_int64)genre_uid);
                (void)sqlite3_step(link_stmt);
                sqlite3_finalize(link_stmt);
            }
            linked++;
        }

        if (saved == '\0') {
            break;
        }
        cursor = separator + 1;
    }
    return true;
}

static void extract_primary_genre(const char *genre_raw, char *primary_out, size_t capacity) {
    copy_text_bounded(primary_out, capacity, genre_raw);
    for (size_t index = 0u; primary_out[index] != '\0'; index++) {
        char character = primary_out[index];
        if (character == ';' || character == ',' || character == '/' || character == '|') {
            primary_out[index] = '\0';
            break;
        }
    }
    trim_whitespace(primary_out);
    if (primary_out[0] == '\0') {
        copy_text_bounded(primary_out, capacity, "Unknown Genre");
    }
}

bool library_db_upsert_track(struct library_db *database,
                             const struct library_db_track_input *input,
                             int64_t existing_track_id, int64_t *track_id_out) {
    if (database == NULL || database->handle == NULL || input == NULL || input->path == NULL ||
        input->path[0] == '\0') {
        return false;
    }

    const char *title = (input->title != NULL && input->title[0] != '\0') ? input->title : "Untitled";
    const char *artist =
        (input->artist != NULL && input->artist[0] != '\0') ? input->artist : "Unknown Artist";
    const char *album_artist =
        (input->album_artist != NULL && input->album_artist[0] != '\0') ? input->album_artist
                                                                        : artist;
    const char *album =
        (input->album != NULL && input->album[0] != '\0') ? input->album : "Unknown Album";
    const char *genre_raw =
        (input->genre != NULL && input->genre[0] != '\0') ? input->genre : "Unknown Genre";

    char primary_genre[GENRE_TOKEN_BYTES];
    extract_primary_genre(genre_raw, primary_genre, sizeof(primary_genre));
    char title_sort[SORT_KEY_BYTES];
    build_sort_key(title, title_sort, sizeof(title_sort));

    pthread_mutex_lock(&database->mutex);

    int64_t artist_id = 0;
    int64_t album_id = 0;
    if (!find_or_create_artist(database->handle, album_artist, &artist_id) ||
        !find_or_create_album(database->handle, input, album, album_artist, artist_id,
                              primary_genre, &album_id)) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    int64_t target_id = existing_track_id;
    if (target_id <= 0) {
        sqlite3_stmt *lookup_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle, "SELECT id FROM tracks WHERE path = ?1;", -1,
                               &lookup_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_text(lookup_stmt, 1, input->path, -1, SQLITE_STATIC);
            if (sqlite3_step(lookup_stmt) == SQLITE_ROW) {
                target_id = sqlite3_column_int64(lookup_stmt, 0);
            }
            sqlite3_finalize(lookup_stmt);
        }
    }

    uint16_t disc_number = input->disc_number > 0u ? input->disc_number : 1u;
    bool ok = false;
    if (target_id > 0) {
        sqlite3_stmt *update_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "UPDATE tracks SET path = ?1, audio_fingerprint = ?2, file_size_bytes = ?3, "
                "mtime_seconds = ?4, format_kind = ?5, title = ?6, title_sort = ?7, "
                "artist_name = ?8, album_id = ?9, artist_id = ?10, genre_raw = ?11, "
                "disc_number = ?12, track_number = ?13, duration_seconds = ?14 WHERE id = ?15;",
                -1, &update_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_text(update_stmt, 1, input->path, -1, SQLITE_STATIC);
            sqlite3_bind_int64(update_stmt, 2, (sqlite3_int64)input->audio_fingerprint);
            sqlite3_bind_int64(update_stmt, 3, (sqlite3_int64)input->file_size_bytes);
            sqlite3_bind_int64(update_stmt, 4, input->mtime_seconds);
            sqlite3_bind_int(update_stmt, 5, input->format_kind);
            sqlite3_bind_text(update_stmt, 6, title, -1, SQLITE_STATIC);
            sqlite3_bind_text(update_stmt, 7, title_sort, -1, SQLITE_STATIC);
            sqlite3_bind_text(update_stmt, 8, artist, -1, SQLITE_STATIC);
            sqlite3_bind_int64(update_stmt, 9, album_id);
            sqlite3_bind_int64(update_stmt, 10, artist_id);
            sqlite3_bind_text(update_stmt, 11, genre_raw, -1, SQLITE_STATIC);
            sqlite3_bind_int(update_stmt, 12, disc_number);
            sqlite3_bind_int(update_stmt, 13, input->track_number);
            sqlite3_bind_int64(update_stmt, 14, (sqlite3_int64)input->duration_seconds);
            sqlite3_bind_int64(update_stmt, 15, target_id);
            ok = (sqlite3_step(update_stmt) == SQLITE_DONE);
            sqlite3_finalize(update_stmt);
        }
    } else {
        sqlite3_stmt *insert_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "INSERT INTO tracks(path, audio_fingerprint, file_size_bytes, mtime_seconds, "
                "format_kind, title, title_sort, artist_name, album_id, artist_id, genre_raw, "
                "disc_number, track_number, duration_seconds, added_at_seconds) "
                "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15);",
                -1, &insert_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_text(insert_stmt, 1, input->path, -1, SQLITE_STATIC);
            sqlite3_bind_int64(insert_stmt, 2, (sqlite3_int64)input->audio_fingerprint);
            sqlite3_bind_int64(insert_stmt, 3, (sqlite3_int64)input->file_size_bytes);
            sqlite3_bind_int64(insert_stmt, 4, input->mtime_seconds);
            sqlite3_bind_int(insert_stmt, 5, input->format_kind);
            sqlite3_bind_text(insert_stmt, 6, title, -1, SQLITE_STATIC);
            sqlite3_bind_text(insert_stmt, 7, title_sort, -1, SQLITE_STATIC);
            sqlite3_bind_text(insert_stmt, 8, artist, -1, SQLITE_STATIC);
            sqlite3_bind_int64(insert_stmt, 9, album_id);
            sqlite3_bind_int64(insert_stmt, 10, artist_id);
            sqlite3_bind_text(insert_stmt, 11, genre_raw, -1, SQLITE_STATIC);
            sqlite3_bind_int(insert_stmt, 12, disc_number);
            sqlite3_bind_int(insert_stmt, 13, input->track_number);
            sqlite3_bind_int64(insert_stmt, 14, (sqlite3_int64)input->duration_seconds);
            sqlite3_bind_int64(insert_stmt, 15, input->added_at_seconds);
            ok = (sqlite3_step(insert_stmt) == SQLITE_DONE);
            sqlite3_finalize(insert_stmt);
            if (ok) {
                target_id = sqlite3_last_insert_rowid(database->handle);
            }
        }
    }

    if (ok) {
        ok = link_track_genres(database->handle, target_id, genre_raw);
    }
    if (ok && track_id_out != NULL) {
        *track_id_out = target_id;
    }

    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_update_track_location(struct library_db *database, int64_t track_id,
                                      const char *new_path, int64_t mtime_seconds) {
    if (database == NULL || database->handle == NULL || track_id <= 0 || new_path == NULL ||
        new_path[0] == '\0') {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle,
                           "UPDATE tracks SET path = ?1, mtime_seconds = ?2 WHERE id = ?3;", -1,
                           &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, new_path, -1, SQLITE_STATIC);
        sqlite3_bind_int64(statement, 2, mtime_seconds);
        sqlite3_bind_int64(statement, 3, track_id);
        ok = (sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(database->handle) > 0);
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_delete_track(struct library_db *database, int64_t track_id) {
    if (database == NULL || database->handle == NULL || track_id <= 0) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool deleted = false;
    if (sqlite3_prepare_v2(database->handle, "DELETE FROM tracks WHERE id = ?1;", -1, &statement,
                           NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, track_id);
        deleted = (sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(database->handle) > 0);
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return deleted;
}

bool library_db_get_track_path(struct library_db *database, int64_t track_id, char *path_out,
                               size_t capacity) {
    if (database == NULL || database->handle == NULL || track_id <= 0 || path_out == NULL ||
        capacity == 0u) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(database->handle, "SELECT path FROM tracks WHERE id = ?1;", -1,
                           &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, track_id);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const unsigned char *path_text = sqlite3_column_text(statement, 0);
            if (path_text != NULL) {
                copy_text_bounded(path_out, capacity, (const char *)path_text);
                found = true;
            }
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

bool library_db_find_track_by_path(struct library_db *database, const char *path,
                                   int64_t *track_id_out, int64_t *album_id_out,
                                   uint64_t *album_uid_out) {
    if (database == NULL || database->handle == NULL || path == NULL || path[0] == '\0') {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT t.id, t.album_id, a.album_uid "
            "FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.path = ?1;",
            -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, path, -1, SQLITE_STATIC);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            if (track_id_out != NULL) {
                *track_id_out = sqlite3_column_int64(statement, 0);
            }
            if (album_id_out != NULL) {
                *album_id_out = sqlite3_column_int64(statement, 1);
            }
            if (album_uid_out != NULL) {
                *album_uid_out = (uint64_t)sqlite3_column_int64(statement, 2);
            }
            found = true;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

bool library_db_recompute_aggregates(struct library_db *database, uint64_t *deleted_album_uids,
                                     uint32_t capacity, uint32_t *deleted_count_out) {
    if (database == NULL || database->handle == NULL) {
        return false;
    }
    if (deleted_count_out != NULL) {
        *deleted_count_out = 0u;
    }

    pthread_mutex_lock(&database->mutex);

    if (deleted_album_uids != NULL && capacity > 0u && deleted_count_out != NULL) {
        sqlite3_stmt *deleted_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "SELECT album_uid FROM albums "
                "WHERE NOT EXISTS (SELECT 1 FROM tracks WHERE tracks.album_id = albums.id);",
                -1, &deleted_stmt, NULL) == SQLITE_OK) {
            uint32_t count = 0u;
            while (count < capacity && sqlite3_step(deleted_stmt) == SQLITE_ROW) {
                deleted_album_uids[count++] = (uint64_t)sqlite3_column_int64(deleted_stmt, 0);
            }
            *deleted_count_out = count;
            sqlite3_finalize(deleted_stmt);
        }
    }

    bool ok =
        execute_sql(database->handle,
                    "DELETE FROM albums WHERE NOT EXISTS "
                    "(SELECT 1 FROM tracks WHERE tracks.album_id = albums.id);") &&
        execute_sql(database->handle,
                    "DELETE FROM artists WHERE NOT EXISTS "
                    "(SELECT 1 FROM albums WHERE albums.artist_id = artists.id) "
                    "AND NOT EXISTS (SELECT 1 FROM tracks WHERE tracks.artist_id = artists.id);") &&
        execute_sql(database->handle,
                    "DELETE FROM genres WHERE NOT EXISTS "
                    "(SELECT 1 FROM track_genres WHERE track_genres.genre_id = genres.id);") &&
        execute_sql(database->handle,
                    "UPDATE albums SET "
                    "  track_count = (SELECT COUNT(*) FROM tracks WHERE tracks.album_id = albums.id),"
                    "  added_at_seconds = COALESCE((SELECT MAX(added_at_seconds) FROM tracks "
                    "                              WHERE tracks.album_id = albums.id), 0);") &&
        execute_sql(database->handle,
                    "UPDATE artists SET "
                    "  album_count = (SELECT COUNT(*) FROM albums WHERE albums.artist_id = artists.id),"
                    "  track_count = (SELECT COUNT(*) FROM tracks WHERE tracks.artist_id = artists.id),"
                    "  added_at_seconds = COALESCE((SELECT MAX(added_at_seconds) FROM albums "
                    "                              WHERE albums.artist_id = artists.id), 0);") &&
        execute_sql(database->handle,
                    "UPDATE genres SET "
                    "  track_count = (SELECT COUNT(*) FROM track_genres "
                    "                 WHERE track_genres.genre_id = genres.id);") &&
        execute_sql(database->handle,
                    "UPDATE playlists SET "
                    "  track_count = (SELECT COUNT(*) FROM playlist_tracks "
                    "                 WHERE playlist_tracks.playlist_id = playlists.id);");

    if (ok) {
        sqlite3_stmt *motif_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "WITH ordered AS ("
                "  SELECT id, (ROW_NUMBER() OVER (ORDER BY title_sort ASC, id ASC) - 1) % ?1 AS motif "
                "  FROM albums"
                ") "
                "UPDATE albums SET motif_id = (SELECT motif FROM ordered WHERE ordered.id = albums.id);",
                -1, &motif_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int(motif_stmt, 1, LIBRARY_COVER_MOTIF_COUNT);
            ok = (sqlite3_step(motif_stmt) == SQLITE_DONE);
            sqlite3_finalize(motif_stmt);
        } else {
            ok = false;
        }
    }

    pthread_mutex_unlock(&database->mutex);
    return ok;
}

void library_db_for_each_track_stamp(struct library_db *database,
                                     library_db_track_stamp_callback callback,
                                     void *callback_context) {
    if (database == NULL || database->handle == NULL || callback == NULL) {
        return;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT id, path, file_size_bytes, mtime_seconds, audio_fingerprint FROM tracks;",
            -1, &statement, NULL) == SQLITE_OK) {
        while (sqlite3_step(statement) == SQLITE_ROW) {
            int64_t track_id = sqlite3_column_int64(statement, 0);
            const char *path = (const char *)sqlite3_column_text(statement, 1);
            uint64_t file_size_bytes = (uint64_t)sqlite3_column_int64(statement, 2);
            int64_t mtime_seconds = sqlite3_column_int64(statement, 3);
            uint64_t audio_fingerprint = (uint64_t)sqlite3_column_int64(statement, 4);
            if (path != NULL) {
                callback(callback_context, track_id, path, file_size_bytes, mtime_seconds,
                         audio_fingerprint);
            }
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
}

static uint32_t query_single_count_at_site(uint32_t operation_id, sqlite3 *handle,
                                           const char *query_template) {
    sqlite3_stmt *statement = NULL;
    uint32_t count = 0u;
    if (diagnostic_sqlite_prepare_v2(operation_id, handle, query_template, -1, &statement,
                                     NULL) == SQLITE_OK) {
        if (sqlite3_step(statement) == SQLITE_ROW) {
            count = (uint32_t)sqlite3_column_int64(statement, 0);
        }
        sqlite3_finalize(statement);
    }
    return count;
}

#define query_single_count(handle, query_template) \
    query_single_count_at_site(__LINE__, handle, query_template)

bool library_db_read_counts(struct library_db *database, struct library_db_counts *counts_out) {
    if (database == NULL || database->handle == NULL || counts_out == NULL) {
        return false;
    }
    memset(counts_out, 0, sizeof(*counts_out));
    pthread_mutex_lock(&database->mutex);
    counts_out->tracks = query_single_count(database->handle, "SELECT COUNT(*) FROM tracks;");
    counts_out->albums = query_single_count(database->handle, "SELECT COUNT(*) FROM albums;");
    counts_out->artists = query_single_count(database->handle, "SELECT COUNT(*) FROM artists;");
    counts_out->genres = query_single_count(database->handle, "SELECT COUNT(*) FROM genres;");
    counts_out->playlists = query_single_count(
        database->handle, "SELECT COUNT(*) FROM playlists WHERE is_dismissed = 0;");
    counts_out->favorite_tracks = query_single_count(
        database->handle, "SELECT COUNT(*) FROM tracks WHERE is_favorite = 1;");
    counts_out->favorite_albums = query_single_count(
        database->handle, "SELECT COUNT(*) FROM albums WHERE is_favorite = 1;");
    counts_out->favorite_artists = query_single_count(
        database->handle, "SELECT COUNT(*) FROM artists WHERE is_favorite = 1;");
    pthread_mutex_unlock(&database->mutex);
    return true;
}

void library_db_read_catalog(struct library_db *database, struct library_catalog *catalog) {
    if (catalog == NULL) {
        return;
    }
    if (database == NULL || database->handle == NULL) {
        memset(&catalog->counts, 0, sizeof(catalog->counts));
        catalog->album_sort_mode = LIBRARY_SORT_ALPHABETICAL;
        catalog->artist_sort_mode = LIBRARY_SORT_ALPHABETICAL;
        catalog->playlists_sort_mode = LIBRARY_SORT_ALPHABETICAL;
        return;
    }
    (void)library_db_read_counts(database, &catalog->counts);
    catalog->album_sort_mode =
        library_db_get_sort_mode(database, LIBRARY_DB_SORT_SCOPE_ALBUMS);
    catalog->artist_sort_mode =
        library_db_get_sort_mode(database, LIBRARY_DB_SORT_SCOPE_ARTISTS);
    catalog->playlists_sort_mode =
        library_db_get_sort_mode(database, LIBRARY_DB_SORT_SCOPE_PLAYLISTS);
    if (catalog->playlists_sort_mode == LIBRARY_SORT_LIKED_FIRST) {
        catalog->playlists_sort_mode = LIBRARY_SORT_ALPHABETICAL;
    }
}

bool library_db_toggle_favorite(struct library_db *database, enum library_db_favorite_kind kind,
                                int64_t row_id, bool *is_favorite_out) {
    if (database == NULL || database->handle == NULL || row_id <= 0) {
        return false;
    }
    const char *table_name = NULL;
    if (kind == LIBRARY_DB_FAVORITE_TRACK) {
        table_name = "tracks";
    } else if (kind == LIBRARY_DB_FAVORITE_ALBUM) {
        table_name = "albums";
    } else if (kind == LIBRARY_DB_FAVORITE_ARTIST) {
        table_name = "artists";
    } else {
        return false;
    }

    pthread_mutex_lock(&database->mutex);
    char update_sql[128];
    snprintf(update_sql, sizeof(update_sql),
             "UPDATE %s SET is_favorite = 1 - is_favorite WHERE id = ?1;", table_name);
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle, update_sql, -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, row_id);
        ok = (sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(database->handle) > 0);
        sqlite3_finalize(statement);
    }
    if (ok && is_favorite_out != NULL) {
        char select_sql[96];
        snprintf(select_sql, sizeof(select_sql), "SELECT is_favorite FROM %s WHERE id = ?1;",
                 table_name);
        sqlite3_stmt *select_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle, select_sql, -1, &select_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(select_stmt, 1, row_id);
            if (sqlite3_step(select_stmt) == SQLITE_ROW) {
                *is_favorite_out = (sqlite3_column_int(select_stmt, 0) != 0);
            }
            sqlite3_finalize(select_stmt);
        }
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

static const char *sort_scope_meta_key(enum library_db_sort_scope scope) {
    if (scope == LIBRARY_DB_SORT_SCOPE_ARTISTS) {
        return "artist_sort_mode";
    }
    if (scope == LIBRARY_DB_SORT_SCOPE_PLAYLISTS) {
        return "playlist_sort_mode";
    }
    return "album_sort_mode";
}

bool library_db_set_sort_mode(struct library_db *database, enum library_db_sort_scope scope,
                              enum library_sort_mode sort_mode) {
    if (database == NULL || database->handle == NULL || sort_mode >= LIBRARY_SORT_MODE_COUNT) {
        return false;
    }
    const char *key = sort_scope_meta_key(scope);
    char value[16];
    snprintf(value, sizeof(value), "%d", (int)sort_mode);
    pthread_mutex_lock(&database->mutex);
    bool ok = set_meta_value(database->handle, key, value);
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

enum library_sort_mode library_db_get_sort_mode(struct library_db *database,
                                                enum library_db_sort_scope scope) {
    if (database == NULL || database->handle == NULL) {
        return LIBRARY_SORT_ALPHABETICAL;
    }
    const char *key = sort_scope_meta_key(scope);
    char value[16];
    pthread_mutex_lock(&database->mutex);
    bool found = get_meta_value(database->handle, key, value, sizeof(value));
    pthread_mutex_unlock(&database->mutex);
    if (!found) {
        return LIBRARY_SORT_ALPHABETICAL;
    }
    int parsed = atoi(value);
    if (parsed < 0 || parsed >= (int)LIBRARY_SORT_MODE_COUNT) {
        return LIBRARY_SORT_ALPHABETICAL;
    }
    return (enum library_sort_mode)parsed;
}

bool library_db_upsert_m3u_playlist(struct library_db *database, const char *name,
                                    const char *source_m3u_path, const char *const *track_paths,
                                    uint32_t track_count) {
    if (database == NULL || database->handle == NULL || name == NULL || name[0] == '\0' ||
        source_m3u_path == NULL || source_m3u_path[0] == '\0') {
        return false;
    }

    uint64_t playlist_uid = hash_two_part_uid("playlist:m3u", source_m3u_path, NULL);
    char name_sort[SORT_KEY_BYTES];
    build_sort_key(name, name_sort, sizeof(name_sort));

    pthread_mutex_lock(&database->mutex);

    int64_t playlist_id = 0;
    int is_dismissed = 0;
    int is_customized = 0;
    sqlite3_stmt *select_stmt = NULL;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT id, is_dismissed, is_customized FROM playlists WHERE playlist_uid = ?1;", -1,
            &select_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(select_stmt, 1, (sqlite3_int64)playlist_uid);
        if (sqlite3_step(select_stmt) == SQLITE_ROW) {
            playlist_id = sqlite3_column_int64(select_stmt, 0);
            is_dismissed = sqlite3_column_int(select_stmt, 1);
            is_customized = sqlite3_column_int(select_stmt, 2);
        }
        sqlite3_finalize(select_stmt);
    }

    if (is_dismissed != 0 || is_customized != 0) {
        pthread_mutex_unlock(&database->mutex);
        return true;
    }

    if (playlist_id == 0) {
        sqlite3_stmt *insert_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "INSERT INTO playlists(playlist_uid, name, name_sort, source_m3u, added_at_seconds) "
                "VALUES(?1, ?2, ?3, ?4, ?5);",
                -1, &insert_stmt, NULL) != SQLITE_OK) {
            pthread_mutex_unlock(&database->mutex);
            return false;
        }
        sqlite3_bind_int64(insert_stmt, 1, (sqlite3_int64)playlist_uid);
        sqlite3_bind_text(insert_stmt, 2, name, -1, SQLITE_STATIC);
        sqlite3_bind_text(insert_stmt, 3, name_sort, -1, SQLITE_STATIC);
        sqlite3_bind_text(insert_stmt, 4, source_m3u_path, -1, SQLITE_STATIC);
        sqlite3_bind_int64(insert_stmt, 5, (sqlite3_int64)time(NULL));
        bool inserted = (sqlite3_step(insert_stmt) == SQLITE_DONE);
        sqlite3_finalize(insert_stmt);
        if (!inserted) {
            pthread_mutex_unlock(&database->mutex);
            return false;
        }
        playlist_id = sqlite3_last_insert_rowid(database->handle);
    } else {
        sqlite3_stmt *clear_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle,
                               "DELETE FROM playlist_tracks WHERE playlist_id = ?1;", -1,
                               &clear_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(clear_stmt, 1, playlist_id);
            (void)sqlite3_step(clear_stmt);
            sqlite3_finalize(clear_stmt);
        }
    }

    uint32_t position = 0u;
    if (track_paths != NULL && track_count > 0u) {
        sqlite3_stmt *insert_track_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "INSERT INTO playlist_tracks(playlist_id, position, track_id) "
                "SELECT ?1, ?2, id FROM tracks WHERE path = ?3;",
                -1, &insert_track_stmt, NULL) == SQLITE_OK) {
            for (uint32_t index = 0u; index < track_count; index++) {
                if (track_paths[index] == NULL) {
                    continue;
                }
                sqlite3_reset(insert_track_stmt);
                sqlite3_bind_int64(insert_track_stmt, 1, playlist_id);
                sqlite3_bind_int64(insert_track_stmt, 2, (sqlite3_int64)position);
                sqlite3_bind_text(insert_track_stmt, 3, track_paths[index], -1, SQLITE_STATIC);
                if (sqlite3_step(insert_track_stmt) == SQLITE_DONE &&
                    sqlite3_changes(database->handle) > 0) {
                    position++;
                }
            }
            sqlite3_finalize(insert_track_stmt);
        }
    }

    sqlite3_stmt *count_stmt = NULL;
    if (sqlite3_prepare_v2(database->handle,
                           "UPDATE playlists SET track_count = ?1 WHERE id = ?2;", -1,
                           &count_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(count_stmt, 1, (sqlite3_int64)position);
        sqlite3_bind_int64(count_stmt, 2, playlist_id);
        (void)sqlite3_step(count_stmt);
        sqlite3_finalize(count_stmt);
    }

    pthread_mutex_unlock(&database->mutex);
    return true;
}

bool library_db_delete_playlist(struct library_db *database, int64_t playlist_id) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *select_stmt = NULL;
    bool has_source_m3u = false;
    bool found = false;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT source_m3u FROM playlists WHERE id = ?1 AND is_dismissed = 0;",
                           -1, &select_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(select_stmt, 1, playlist_id);
        if (sqlite3_step(select_stmt) == SQLITE_ROW) {
            found = true;
            has_source_m3u = (sqlite3_column_type(select_stmt, 0) != SQLITE_NULL);
        }
        sqlite3_finalize(select_stmt);
    }
    if (!found) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    bool ok = false;
    if (has_source_m3u) {
        sqlite3_stmt *dismiss_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "UPDATE playlists SET is_dismissed = 1, track_count = 0 WHERE id = ?1;", -1,
                &dismiss_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(dismiss_stmt, 1, playlist_id);
            ok = (sqlite3_step(dismiss_stmt) == SQLITE_DONE);
            sqlite3_finalize(dismiss_stmt);
        }
        sqlite3_stmt *clear_stmt = NULL;
        if (ok && sqlite3_prepare_v2(database->handle,
                                     "DELETE FROM playlist_tracks WHERE playlist_id = ?1;", -1,
                                     &clear_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(clear_stmt, 1, playlist_id);
            (void)sqlite3_step(clear_stmt);
            sqlite3_finalize(clear_stmt);
        }
    } else {
        sqlite3_stmt *delete_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle, "DELETE FROM playlists WHERE id = ?1;", -1,
                               &delete_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(delete_stmt, 1, playlist_id);
            ok = (sqlite3_step(delete_stmt) == SQLITE_DONE);
            sqlite3_finalize(delete_stmt);
        }
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

static bool trim_playlist_name(const char *input, char *trimmed_out, size_t capacity) {
    if (input == NULL || trimmed_out == NULL || capacity == 0u) {
        return false;
    }
    const char *start = input;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') {
        start++;
    }
    size_t len = strlen(start);
    while (len > 0u && (start[len - 1u] == ' ' || start[len - 1u] == '\t' ||
                        start[len - 1u] == '\r' || start[len - 1u] == '\n')) {
        len--;
    }
    if (len == 0u) {
        trimmed_out[0] = '\0';
        return false;
    }
    if (len >= capacity) {
        len = capacity - 1u;
    }
    memcpy(trimmed_out, start, len);
    trimmed_out[len] = '\0';
    return true;
}

static bool playlist_name_exists_locked(sqlite3 *handle, const char *trimmed_name,
                                        int64_t exclude_playlist_id) {
    sqlite3_stmt *stmt = NULL;
    bool exists = false;
    if (sqlite3_prepare_v2(
            handle,
            "SELECT 1 FROM playlists WHERE is_dismissed = 0 AND id != ?1 "
            "AND LOWER(name) = LOWER(?2) LIMIT 1;",
            -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, exclude_playlist_id);
        sqlite3_bind_text(stmt, 2, trimmed_name, -1, SQLITE_STATIC);
        exists = (sqlite3_step(stmt) == SQLITE_ROW);
        sqlite3_finalize(stmt);
    }
    return exists;
}

bool library_db_playlist_name_exists(struct library_db *database, const char *name,
                                     int64_t exclude_playlist_id) {
    if (database == NULL || database->handle == NULL || name == NULL) {
        return false;
    }
    char trimmed[LIBRARY_DB_ROW_TEXT_BYTES];
    if (!trim_playlist_name(name, trimmed, sizeof(trimmed))) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    bool exists = playlist_name_exists_locked(database->handle, trimmed, exclude_playlist_id);
    pthread_mutex_unlock(&database->mutex);
    return exists;
}

bool library_db_create_playlist(struct library_db *database, const char *name,
                                int64_t added_at_seconds, int64_t *playlist_id_out) {
    if (database == NULL || database->handle == NULL || name == NULL) {
        return false;
    }
    char trimmed[LIBRARY_DB_ROW_TEXT_BYTES];
    if (!trim_playlist_name(name, trimmed, sizeof(trimmed))) {
        return false;
    }
    char name_sort[SORT_KEY_BYTES];
    build_sort_key(trimmed, name_sort, sizeof(name_sort));
    int64_t timestamp = (added_at_seconds > 0) ? added_at_seconds : (int64_t)time(NULL);

    pthread_mutex_lock(&database->mutex);
    if (playlist_name_exists_locked(database->handle, trimmed, 0)) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    char uid_seed[160];
    uint64_t uid = 0u;
    for (uint32_t attempt = 0u; attempt < 16u; attempt++) {
        snprintf(uid_seed, sizeof(uid_seed), "%s:%lld:%u", trimmed, (long long)timestamp, attempt);
        uid = hash_two_part_uid("playlist:user", uid_seed, NULL);
        sqlite3_stmt *chk = NULL;
        bool clash = false;
        if (sqlite3_prepare_v2(database->handle,
                               "SELECT 1 FROM playlists WHERE playlist_uid = ?1 LIMIT 1;", -1,
                               &chk, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(chk, 1, (sqlite3_int64)uid);
            clash = (sqlite3_step(chk) == SQLITE_ROW);
            sqlite3_finalize(chk);
        }
        if (!clash) {
            break;
        }
    }

    sqlite3_stmt *stmt = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(
            database->handle,
            "INSERT INTO playlists(playlist_uid, name, name_sort, added_at_seconds, sort_mode) "
            "VALUES(?1, ?2, ?3, ?4, ?5);",
            -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)uid);
        sqlite3_bind_text(stmt, 2, trimmed, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 3, name_sort, -1, SQLITE_STATIC);
        sqlite3_bind_int64(stmt, 4, timestamp);
        sqlite3_bind_int(stmt, 5, (int)LIBRARY_SORT_OLDEST);
        ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
    }
    if (ok && playlist_id_out != NULL) {
        *playlist_id_out = sqlite3_last_insert_rowid(database->handle);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_rename_playlist(struct library_db *database, int64_t playlist_id,
                                const char *new_name) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0 || new_name == NULL) {
        return false;
    }
    char trimmed[LIBRARY_DB_ROW_TEXT_BYTES];
    if (!trim_playlist_name(new_name, trimmed, sizeof(trimmed))) {
        return false;
    }
    char name_sort[SORT_KEY_BYTES];
    build_sort_key(trimmed, name_sort, sizeof(name_sort));

    pthread_mutex_lock(&database->mutex);
    if (playlist_name_exists_locked(database->handle, trimmed, playlist_id)) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }
    sqlite3_stmt *stmt = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(
            database->handle,
            "UPDATE playlists SET name = ?1, name_sort = ?2, "
            "is_customized = CASE WHEN source_m3u IS NOT NULL THEN 1 ELSE is_customized END "
            "WHERE id = ?3 AND is_dismissed = 0;",
            -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, trimmed, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 2, name_sort, -1, SQLITE_STATIC);
        sqlite3_bind_int64(stmt, 3, playlist_id);
        ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(database->handle) > 0);
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_get_playlist_name(struct library_db *database, int64_t playlist_id, char *name_out,
                                  size_t capacity) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0 || name_out == NULL ||
        capacity == 0u) {
        return false;
    }
    name_out[0] = '\0';
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *stmt = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT name FROM playlists WHERE id = ?1 AND is_dismissed = 0;", -1,
                           &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, playlist_id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *name = (const char *)sqlite3_column_text(stmt, 0);
            copy_text_bounded(name_out, capacity, name != NULL ? name : "");
            found = true;
        }
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

static enum library_sort_mode get_playlist_sort_mode_locked(sqlite3 *handle, int64_t playlist_id) {
    sqlite3_stmt *stmt = NULL;
    enum library_sort_mode mode = LIBRARY_SORT_OLDEST;
    if (sqlite3_prepare_v2(handle,
                           "SELECT sort_mode FROM playlists WHERE id = ?1 AND is_dismissed = 0;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, playlist_id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            int raw_mode = sqlite3_column_int(stmt, 0);
            if (raw_mode >= 0 && raw_mode < (int)LIBRARY_SORT_MODE_COUNT) {
                mode = (enum library_sort_mode)raw_mode;
            }
        }
        sqlite3_finalize(stmt);
    }
    return mode;
}

enum library_sort_mode library_db_get_playlist_sort_mode(struct library_db *database,
                                                          int64_t playlist_id) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0) {
        return LIBRARY_SORT_OLDEST;
    }
    pthread_mutex_lock(&database->mutex);
    enum library_sort_mode mode = get_playlist_sort_mode_locked(database->handle, playlist_id);
    pthread_mutex_unlock(&database->mutex);
    return mode;
}

bool library_db_set_playlist_sort_mode(struct library_db *database, int64_t playlist_id,
                                       enum library_sort_mode sort_mode) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0 ||
        sort_mode >= LIBRARY_SORT_MODE_COUNT) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *stmt = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle,
                           "UPDATE playlists SET sort_mode = ?1 WHERE id = ?2 AND is_dismissed = 0;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, (int)sort_mode);
        sqlite3_bind_int64(stmt, 2, playlist_id);
        ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(database->handle) > 0);
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_playlist_contains_track(struct library_db *database, int64_t playlist_id,
                                        int64_t track_id) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0 || track_id <= 0) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *stmt = NULL;
    bool contains = false;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT 1 FROM playlist_tracks WHERE playlist_id = ?1 AND track_id = ?2 "
                           "LIMIT 1;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, playlist_id);
        sqlite3_bind_int64(stmt, 2, track_id);
        contains = (sqlite3_step(stmt) == SQLITE_ROW);
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&database->mutex);
    return contains;
}

uint32_t library_db_fetch_playlist_track_ids(struct library_db *database, int64_t playlist_id,
                                             int64_t *track_ids_out, uint32_t capacity) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0 ||
        track_ids_out == NULL || capacity == 0u) {
        return 0u;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *stmt = NULL;
    uint32_t count = 0u;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT track_id FROM playlist_tracks WHERE playlist_id = ?1 "
                           "ORDER BY position ASC LIMIT ?2;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, playlist_id);
        sqlite3_bind_int(stmt, 2, (int)capacity);
        while (count < capacity && sqlite3_step(stmt) == SQLITE_ROW) {
            track_ids_out[count++] = sqlite3_column_int64(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&database->mutex);
    return count;
}

bool library_db_apply_playlist_tracks_diff(struct library_db *database, int64_t playlist_id,
                                           const int64_t *add_track_ids, uint32_t add_count,
                                           const int64_t *remove_track_ids, uint32_t remove_count) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    bool ok = true;
    if (remove_track_ids != NULL && remove_count > 0u) {
        sqlite3_stmt *del_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "DELETE FROM playlist_tracks WHERE playlist_id = ?1 AND track_id = ?2;", -1,
                &del_stmt, NULL) == SQLITE_OK) {
            for (uint32_t idx = 0u; idx < remove_count; idx++) {
                sqlite3_reset(del_stmt);
                sqlite3_bind_int64(del_stmt, 1, playlist_id);
                sqlite3_bind_int64(del_stmt, 2, remove_track_ids[idx]);
                if (sqlite3_step(del_stmt) != SQLITE_DONE) {
                    ok = false;
                    break;
                }
            }
            sqlite3_finalize(del_stmt);
        } else {
            ok = false;
        }
    }

    if (ok && add_track_ids != NULL && add_count > 0u) {
        sqlite3_stmt *ins_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "INSERT INTO playlist_tracks(playlist_id, position, track_id) "
                "SELECT ?1, COALESCE((SELECT MAX(position) + 1 FROM playlist_tracks "
                "WHERE playlist_id = ?1), 0), ?2 "
                "WHERE NOT EXISTS(SELECT 1 FROM playlist_tracks "
                "WHERE playlist_id = ?1 AND track_id = ?2);",
                -1, &ins_stmt, NULL) == SQLITE_OK) {
            for (uint32_t idx = 0u; idx < add_count; idx++) {
                sqlite3_reset(ins_stmt);
                sqlite3_bind_int64(ins_stmt, 1, playlist_id);
                sqlite3_bind_int64(ins_stmt, 2, add_track_ids[idx]);
                if (sqlite3_step(ins_stmt) != SQLITE_DONE) {
                    ok = false;
                    break;
                }
            }
            sqlite3_finalize(ins_stmt);
        } else {
            ok = false;
        }
    }

    if (ok) {
        sqlite3_stmt *upd_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "UPDATE playlists SET track_count = (SELECT COUNT(*) FROM playlist_tracks "
                "WHERE playlist_id = ?1), "
                "is_customized = CASE WHEN source_m3u IS NOT NULL THEN 1 ELSE is_customized END "
                "WHERE id = ?1;",
                -1, &upd_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(upd_stmt, 1, playlist_id);
            ok = (sqlite3_step(upd_stmt) == SQLITE_DONE);
            sqlite3_finalize(upd_stmt);
        } else {
            ok = false;
        }
    }

    if (ok) {
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_put_m3u_file(struct library_db *database, const char *path,
                             uint64_t file_size_bytes, int64_t mtime_seconds) {
    if (database == NULL || database->handle == NULL || path == NULL || path[0] == '\0') {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(
            database->handle,
            "INSERT INTO m3u_files(path, mtime_seconds, file_size_bytes) VALUES(?1, ?2, ?3) "
            "ON CONFLICT(path) DO UPDATE SET mtime_seconds = excluded.mtime_seconds, "
            "file_size_bytes = excluded.file_size_bytes;",
            -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, path, -1, SQLITE_STATIC);
        sqlite3_bind_int64(statement, 2, mtime_seconds);
        sqlite3_bind_int64(statement, 3, (sqlite3_int64)file_size_bytes);
        ok = (sqlite3_step(statement) == SQLITE_DONE);
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_remove_m3u_file(struct library_db *database, const char *path) {
    if (database == NULL || database->handle == NULL || path == NULL || path[0] == '\0') {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *file_stmt = NULL;
    if (sqlite3_prepare_v2(database->handle, "DELETE FROM m3u_files WHERE path = ?1;", -1,
                           &file_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(file_stmt, 1, path, -1, SQLITE_STATIC);
        (void)sqlite3_step(file_stmt);
        sqlite3_finalize(file_stmt);
    }
    sqlite3_stmt *playlist_stmt = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle, "DELETE FROM playlists WHERE source_m3u = ?1;", -1,
                           &playlist_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(playlist_stmt, 1, path, -1, SQLITE_STATIC);
        ok = (sqlite3_step(playlist_stmt) == SQLITE_DONE);
        sqlite3_finalize(playlist_stmt);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

void library_db_for_each_m3u_file(struct library_db *database,
                                  library_db_m3u_stamp_callback callback, void *callback_context) {
    if (database == NULL || database->handle == NULL || callback == NULL) {
        return;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT path, file_size_bytes, mtime_seconds FROM m3u_files;", -1,
                           &statement, NULL) == SQLITE_OK) {
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const char *path = (const char *)sqlite3_column_text(statement, 0);
            uint64_t size = (uint64_t)sqlite3_column_int64(statement, 1);
            int64_t mtime = sqlite3_column_int64(statement, 2);
            if (path != NULL) {
                callback(callback_context, path, size, mtime);
            }
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
}

static const char *order_clause_for_collection(enum library_db_collection_kind kind,
                                               enum library_sort_mode sort_mode) {
    if (kind == LIBRARY_DB_COLLECTION_ALBUMS || kind == LIBRARY_DB_COLLECTION_ALBUMS_FAVORITES ||
        kind == LIBRARY_DB_COLLECTION_ALBUMS_ARTIST) {
        switch (sort_mode) {
            case LIBRARY_SORT_REVERSE_ALPHABETICAL:
                return "ORDER BY a.title_sort DESC, a.id DESC";
            case LIBRARY_SORT_LIKED_FIRST:
                return "ORDER BY a.is_favorite DESC, a.title_sort ASC, a.id ASC";
            case LIBRARY_SORT_RECENT:
                return "ORDER BY a.added_at_seconds DESC, a.title_sort ASC, a.id ASC";
            case LIBRARY_SORT_OLDEST:
                return "ORDER BY a.added_at_seconds ASC, a.title_sort ASC, a.id ASC";
            case LIBRARY_SORT_ALPHABETICAL:
            default:
                return "ORDER BY a.title_sort ASC, a.id ASC";
        }
    }
    if (kind == LIBRARY_DB_COLLECTION_ARTISTS) {
        switch (sort_mode) {
            case LIBRARY_SORT_REVERSE_ALPHABETICAL:
                return "ORDER BY ar.name_sort DESC, ar.id DESC";
            case LIBRARY_SORT_LIKED_FIRST:
                return "ORDER BY ar.is_favorite DESC, ar.name_sort ASC, ar.id ASC";
            case LIBRARY_SORT_RECENT:
                return "ORDER BY ar.added_at_seconds DESC, ar.name_sort ASC, ar.id ASC";
            case LIBRARY_SORT_OLDEST:
                return "ORDER BY ar.added_at_seconds ASC, ar.name_sort ASC, ar.id ASC";
            case LIBRARY_SORT_ALPHABETICAL:
            default:
                return "ORDER BY ar.name_sort ASC, ar.id ASC";
        }
    }
    if (kind == LIBRARY_DB_COLLECTION_PLAYLISTS) {
        switch (sort_mode) {
            case LIBRARY_SORT_REVERSE_ALPHABETICAL:
                return "ORDER BY p.name_sort DESC, p.id DESC";
            case LIBRARY_SORT_RECENT:
                return "ORDER BY p.added_at_seconds DESC, p.id DESC";
            case LIBRARY_SORT_OLDEST:
                return "ORDER BY p.added_at_seconds ASC, p.id ASC";
            case LIBRARY_SORT_LIKED_FIRST:
            case LIBRARY_SORT_ALPHABETICAL:
            default:
                return "ORDER BY p.name_sort ASC, p.id ASC";
        }
    }
    if (kind == LIBRARY_DB_COLLECTION_TRACKS_PLAYLIST) {
        switch (sort_mode) {
            case LIBRARY_SORT_REVERSE_ALPHABETICAL:
                return "ORDER BY t.title_sort DESC, t.id DESC";
            case LIBRARY_SORT_LIKED_FIRST:
                return "ORDER BY t.is_favorite DESC, t.title_sort ASC, t.id ASC";
            case LIBRARY_SORT_RECENT:
                return "ORDER BY pt.position DESC";
            case LIBRARY_SORT_OLDEST:
                return "ORDER BY pt.position ASC";
            case LIBRARY_SORT_ALPHABETICAL:
            default:
                return "ORDER BY t.title_sort ASC, t.id ASC";
        }
    }
    if (kind == LIBRARY_DB_COLLECTION_TRACKS_ALL) {
        switch (sort_mode) {
            case LIBRARY_SORT_REVERSE_ALPHABETICAL:
                return "ORDER BY t.title_sort DESC, t.id DESC";
            case LIBRARY_SORT_LIKED_FIRST:
                return "ORDER BY t.is_favorite DESC, t.title_sort ASC, t.id ASC";
            case LIBRARY_SORT_RECENT:
                return "ORDER BY t.added_at_seconds DESC, t.id DESC";
            case LIBRARY_SORT_OLDEST:
                return "ORDER BY t.added_at_seconds ASC, t.id ASC";
            case LIBRARY_SORT_ALPHABETICAL:
            default:
                return "ORDER BY t.title_sort ASC, t.id ASC";
        }
    }
    return "";
}

uint32_t library_db_count(struct library_db *database,
                          const struct library_db_collection *collection) {
    if (database == NULL || database->handle == NULL || collection == NULL) {
        return 0u;
    }

    const char *sql = NULL;
    bool bind_context = false;
    switch (collection->kind) {
        case LIBRARY_DB_COLLECTION_ALBUMS:
            sql = "SELECT COUNT(*) FROM albums;";
            break;
        case LIBRARY_DB_COLLECTION_ALBUMS_FAVORITES:
            sql = "SELECT COUNT(*) FROM albums WHERE is_favorite = 1;";
            break;
        case LIBRARY_DB_COLLECTION_ALBUMS_ARTIST:
            sql = "SELECT COUNT(*) FROM albums WHERE artist_id = ?1;";
            bind_context = true;
            break;
        case LIBRARY_DB_COLLECTION_ARTISTS:
            sql = "SELECT COUNT(*) FROM artists;";
            break;
        case LIBRARY_DB_COLLECTION_GENRES:
            sql = "SELECT COUNT(*) FROM genres;";
            break;
        case LIBRARY_DB_COLLECTION_PLAYLISTS:
            sql = "SELECT COUNT(*) FROM playlists WHERE is_dismissed = 0;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ALL:
            sql = "SELECT COUNT(*) FROM tracks;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_FAVORITES:
            sql = "SELECT COUNT(*) FROM tracks WHERE is_favorite = 1;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ALBUM:
            sql = "SELECT COUNT(*) FROM tracks WHERE album_id = ?1;";
            bind_context = true;
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ARTIST:
            sql = "SELECT COUNT(*) FROM tracks WHERE artist_id = ?1;";
            bind_context = true;
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_GENRE:
            sql = "SELECT COUNT(*) FROM track_genres WHERE genre_id = ?1;";
            bind_context = true;
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_PLAYLIST:
            sql = "SELECT COUNT(*) FROM playlist_tracks WHERE playlist_id = ?1;";
            bind_context = true;
            break;
        default:
            return 0u;
    }

    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    uint32_t count = 0u;
    if (sqlite3_prepare_v2(database->handle, sql, -1, &statement, NULL) == SQLITE_OK) {
        if (bind_context) {
            sqlite3_bind_int64(statement, 1, collection->context_id);
        }
        if (sqlite3_step(statement) == SQLITE_ROW) {
            count = (uint32_t)sqlite3_column_int64(statement, 0);
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return count;
}

static bool prepare_window_statement(sqlite3 *handle, const struct library_db_collection *collection,
                                     enum library_sort_mode sort_mode, uint32_t offset,
                                     int32_t limit, sqlite3_stmt **statement_out) {
    char sql[SQL_STATEMENT_BYTES];
    bool bind_context = false;

    switch (collection->kind) {
        case LIBRARY_DB_COLLECTION_ALBUMS:
        case LIBRARY_DB_COLLECTION_ALBUMS_FAVORITES:
        case LIBRARY_DB_COLLECTION_ALBUMS_ARTIST: {
            const char *where_clause = "";
            if (collection->kind == LIBRARY_DB_COLLECTION_ALBUMS_FAVORITES) {
                where_clause = "WHERE a.is_favorite = 1 ";
            } else if (collection->kind == LIBRARY_DB_COLLECTION_ALBUMS_ARTIST) {
                where_clause = "WHERE a.artist_id = ?1 ";
                bind_context = true;
            }
            snprintf(sql, sizeof(sql),
                     "SELECT a.id, a.album_uid, a.id, a.added_at_seconds, a.track_count, 0, "
                     "a.year, 0, 0, a.motif_id, a.cover_source_kind, a.cover_cache_status, "
                     "a.is_favorite, a.title, a.artist_name "
                     "FROM albums a %s%s LIMIT ?2 OFFSET ?3;",
                     where_clause, order_clause_for_collection(collection->kind, sort_mode));
            break;
        }
        case LIBRARY_DB_COLLECTION_ARTISTS:
            snprintf(sql, sizeof(sql),
                     "SELECT ar.id, ar.artist_uid, 0, ar.added_at_seconds, ar.album_count, 0, "
                     "0, 0, 0, 0, 0, 0, ar.is_favorite, ar.name, '' "
                     "FROM artists ar %s LIMIT ?2 OFFSET ?3;",
                     order_clause_for_collection(collection->kind, sort_mode));
            break;
        case LIBRARY_DB_COLLECTION_GENRES:
            snprintf(sql, sizeof(sql),
                     "SELECT g.id, g.genre_uid, 0, 0, g.track_count, 0, 0, 0, 0, 0, 0, 0, 0, "
                     "g.name, '' FROM genres g ORDER BY g.name_sort ASC, g.id ASC LIMIT ?2 OFFSET ?3;");
            break;
        case LIBRARY_DB_COLLECTION_PLAYLISTS:
            snprintf(sql, sizeof(sql),
                     "SELECT p.id, p.playlist_uid, 0, p.added_at_seconds, p.track_count, 0, 0, 0, "
                     "0, 0, 0, 0, 0, p.name, '' FROM playlists p WHERE p.is_dismissed = 0 "
                     "%s LIMIT ?2 OFFSET ?3;",
                     order_clause_for_collection(collection->kind, sort_mode));
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ALL:
            snprintf(sql, sizeof(sql),
                     "SELECT t.id, t.audio_fingerprint, t.album_id, t.added_at_seconds, 0, "
                     "t.duration_seconds, 0, t.track_number, t.disc_number, 0, 0, 0, "
                     "t.is_favorite, t.title, t.artist_name "
                     "FROM tracks t %s LIMIT ?2 OFFSET ?3;",
                     order_clause_for_collection(collection->kind, sort_mode));
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_FAVORITES:
            snprintf(sql, sizeof(sql),
                     "SELECT t.id, t.audio_fingerprint, t.album_id, t.added_at_seconds, 0, "
                     "t.duration_seconds, 0, t.track_number, t.disc_number, 0, 0, 0, "
                     "t.is_favorite, t.title, t.artist_name "
                     "FROM tracks t WHERE t.is_favorite = 1 "
                     "ORDER BY t.title_sort ASC, t.id ASC LIMIT ?2 OFFSET ?3;");
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ALBUM:
            bind_context = true;
            snprintf(sql, sizeof(sql),
                     "SELECT t.id, t.audio_fingerprint, t.album_id, t.added_at_seconds, 0, "
                     "t.duration_seconds, 0, t.track_number, t.disc_number, 0, 0, 0, "
                     "t.is_favorite, t.title, t.artist_name "
                     "FROM tracks t WHERE t.album_id = ?1 "
                     "ORDER BY t.disc_number ASC, "
                     "CASE WHEN t.track_number > 0 THEN t.track_number ELSE %u END ASC, "
                     "t.title_sort ASC, t.id ASC LIMIT ?2 OFFSET ?3;",
                     UNORDERED_TRACK_NUMBER);
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ARTIST:
            bind_context = true;
            snprintf(sql, sizeof(sql),
                     "SELECT t.id, t.audio_fingerprint, t.album_id, t.added_at_seconds, 0, "
                     "t.duration_seconds, 0, t.track_number, t.disc_number, 0, 0, 0, "
                     "t.is_favorite, t.title, a.title "
                     "FROM tracks t JOIN albums a ON a.id = t.album_id "
                     "WHERE t.artist_id = ?1 ORDER BY t.title_sort ASC, t.id ASC LIMIT ?2 OFFSET ?3;");
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_GENRE:
            bind_context = true;
            snprintf(sql, sizeof(sql),
                     "SELECT t.id, t.audio_fingerprint, t.album_id, t.added_at_seconds, 0, "
                     "t.duration_seconds, 0, t.track_number, t.disc_number, 0, 0, 0, "
                     "t.is_favorite, t.title, t.artist_name "
                     "FROM track_genres tg JOIN tracks t ON t.id = tg.track_id "
                     "WHERE tg.genre_id = ?1 ORDER BY t.title_sort ASC, t.id ASC LIMIT ?2 OFFSET ?3;");
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_PLAYLIST:
            bind_context = true;
            snprintf(sql, sizeof(sql),
                     "SELECT t.id, t.audio_fingerprint, t.album_id, t.added_at_seconds, 0, "
                     "t.duration_seconds, 0, t.track_number, t.disc_number, 0, 0, 0, "
                     "t.is_favorite, t.title, t.artist_name "
                     "FROM playlist_tracks pt JOIN tracks t ON t.id = pt.track_id "
                     "WHERE pt.playlist_id = ?1 %s LIMIT ?2 OFFSET ?3;",
                     order_clause_for_collection(collection->kind, sort_mode));
            break;
        default:
            return false;
    }

    if (sqlite3_prepare_v2(handle, sql, -1, statement_out, NULL) != SQLITE_OK) {
        return false;
    }
    if (bind_context) {
        sqlite3_bind_int64(*statement_out, 1, collection->context_id);
    }
    sqlite3_bind_int(*statement_out, 2, limit);
    sqlite3_bind_int64(*statement_out, 3, (sqlite3_int64)offset);
    return true;
}

uint32_t library_db_fetch_window(struct library_db *database,
                                 const struct library_db_collection *collection,
                                 enum library_sort_mode sort_mode, uint32_t offset, uint32_t limit,
                                 struct library_db_row *rows_out) {
    if (database == NULL || database->handle == NULL || collection == NULL || rows_out == NULL ||
        limit == 0u) {
        return 0u;
    }
    uint32_t clamped_limit = (limit > LIBRARY_DB_MAX_WINDOW_ROWS) ? LIBRARY_DB_MAX_WINDOW_ROWS : limit;

    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    uint32_t count = 0u;
    if (prepare_window_statement(database->handle, collection, sort_mode, offset,
                                 (int32_t)clamped_limit, &statement)) {
        while (count < clamped_limit && sqlite3_step(statement) == SQLITE_ROW) {
            struct library_db_row *row = &rows_out[count++];
            memset(row, 0, sizeof(*row));
            row->id = sqlite3_column_int64(statement, 0);
            row->uid = (uint64_t)sqlite3_column_int64(statement, 1);
            row->album_id = sqlite3_column_int64(statement, 2);
            row->added_at_seconds = sqlite3_column_int64(statement, 3);
            row->count = (uint32_t)sqlite3_column_int64(statement, 4);
            row->duration_seconds = (uint32_t)sqlite3_column_int64(statement, 5);
            row->year = (uint16_t)sqlite3_column_int(statement, 6);
            row->track_number = (uint16_t)sqlite3_column_int(statement, 7);
            row->disc_number = (uint16_t)sqlite3_column_int(statement, 8);
            row->motif_id = (uint8_t)sqlite3_column_int(statement, 9);
            row->cover_source_kind = (uint8_t)sqlite3_column_int(statement, 10);
            row->cover_cache_status = (uint8_t)sqlite3_column_int(statement, 11);
            row->is_favorite = (sqlite3_column_int(statement, 12) != 0);
            copy_text_bounded(row->title, sizeof(row->title),
                              (const char *)sqlite3_column_text(statement, 13));
            copy_text_bounded(row->subtitle, sizeof(row->subtitle),
                              (const char *)sqlite3_column_text(statement, 14));
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return count;
}

static char normalize_anchor_letter(const char *label) {
    if (label == NULL) {
        return '#';
    }
    size_t index = 0u;
    while (label[index] != '\0' && isspace((unsigned char)label[index])) {
        index++;
    }
    char first = label[index];
    if (first >= 'a' && first <= 'z') {
        first = (char)(first - ('a' - 'A'));
    }
    return (first >= 'A' && first <= 'Z') ? first : '#';
}

static bool has_month_key(const int32_t *month_keys, uint32_t count, int32_t target) {
    for (uint32_t index = 0u; index < count; index++) {
        if (month_keys[index] == target) {
            return true;
        }
    }
    return false;
}

static bool has_anchor_key(const struct library_seek_anchor *anchors, uint32_t count,
                           const char *key) {
    for (uint32_t index = 0u; index < count; index++) {
        if (strcmp(anchors[index].key, key) == 0) {
            return true;
        }
    }
    return false;
}

uint32_t library_db_build_seek_anchors(struct library_db *database,
                                       const struct library_db_collection *collection,
                                       enum library_sort_mode sort_mode,
                                       struct library_seek_anchor *anchors_out,
                                       uint32_t max_anchors) {
    if (database == NULL || database->handle == NULL || collection == NULL ||
        anchors_out == NULL || max_anchors == 0u) {
        return 0u;
    }

    static const char *const MONTH_NAMES[MONTHS_PER_YEAR] = {
        "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

    bool is_album_collection = collection->kind == LIBRARY_DB_COLLECTION_ALBUMS ||
                               collection->kind == LIBRARY_DB_COLLECTION_ALBUMS_FAVORITES ||
                               collection->kind == LIBRARY_DB_COLLECTION_ALBUMS_ARTIST;
    bool supports_date_mode =
        is_album_collection || collection->kind == LIBRARY_DB_COLLECTION_ARTISTS;
    bool is_date_sort =
        supports_date_mode && (sort_mode == LIBRARY_SORT_RECENT || sort_mode == LIBRARY_SORT_OLDEST);
    bool is_liked_sort = supports_date_mode && (sort_mode == LIBRARY_SORT_LIKED_FIRST);

    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    if (!prepare_window_statement(database->handle, collection, sort_mode, 0u, -1, &statement)) {
        pthread_mutex_unlock(&database->mutex);
        return 0u;
    }

    uint32_t granularity = 2u; /* 0=year, 1=month, 2=day */
    if (is_date_sort) {
        int32_t distinct_months[32];
        uint32_t month_count = 0u;
        while (sqlite3_step(statement) == SQLITE_ROW) {
            int64_t added_at = sqlite3_column_int64(statement, 3);
            if (added_at <= 0) {
                continue;
            }
            time_t added_at_time = (time_t)added_at;
            struct tm utc_calendar;
            if (gmtime_r(&added_at_time, &utc_calendar) != NULL) {
                int32_t month_key = (utc_calendar.tm_year + 1900) * 16 + utc_calendar.tm_mon;
                if (!has_month_key(distinct_months, month_count, month_key)) {
                    if (month_count < 32u) {
                        distinct_months[month_count++] = month_key;
                    }
                    if (month_count > SEEK_YEAR_THRESHOLD_MONTHS) {
                        break;
                    }
                }
            }
        }
        granularity = (month_count > SEEK_YEAR_THRESHOLD_MONTHS) ? 0u
                      : (month_count >= SEEK_MIN_GROUPS ? 1u : 2u);
        sqlite3_reset(statement);
    }

    uint32_t anchor_count = 0u;
    uint32_t item_index = 0u;
    uint64_t previous_cover_album_uid = 0u;
    while ((anchor_count < max_anchors || is_album_collection) &&
           sqlite3_step(statement) == SQLITE_ROW) {
        uint64_t cover_album_uid = 0u;
        if (is_album_collection && sqlite3_column_int(statement, 10) != LIBRARY_COVER_NONE) {
            cover_album_uid = (uint64_t)sqlite3_column_int64(statement, 1);
        }
        if (is_album_collection && anchor_count > 0u) {
            struct library_seek_anchor *previous_anchor = &anchors_out[anchor_count - 1u];
            if (item_index - previous_anchor->first_item_index == 1u) {
                previous_anchor->cover_album_uids[LIBRARY_SEEK_COVER_NEXT] = cover_album_uid;
            }
        }
        /* A capped album scan needs just one more row for the last anchor's neighbor. */
        if (anchor_count == max_anchors) {
            break;
        }
        int64_t added_at = sqlite3_column_int64(statement, 3);
        bool is_favorite = (sqlite3_column_int(statement, 12) != 0);
        const char *title = (const char *)sqlite3_column_text(statement, 13);

        struct library_seek_anchor candidate;
        memset(&candidate, 0, sizeof(candidate));
        candidate.first_item_index = item_index;
        candidate.cover_album_uids[LIBRARY_SEEK_COVER_CENTER] = cover_album_uid;
        candidate.cover_album_uids[LIBRARY_SEEK_COVER_PREVIOUS] = previous_cover_album_uid;
        previous_cover_album_uid = cover_album_uid;

        if (is_date_sort) {
            candidate.is_date_mode = true;
            if (added_at <= 0) {
                copy_text_bounded(candidate.key, sizeof(candidate.key), "date:unknown");
                copy_text_bounded(candidate.primary, sizeof(candidate.primary), "\xE2\x80\x94");
                copy_text_bounded(candidate.sub_label, sizeof(candidate.sub_label), "NO DATE");
                copy_text_bounded(candidate.short_label, sizeof(candidate.short_label),
                                  "\xE2\x80\x94");
            } else {
                time_t added_at_time = (time_t)added_at;
                struct tm utc_calendar;
                (void)gmtime_r(&added_at_time, &utc_calendar);
                int year_full = utc_calendar.tm_year + 1900;
                int short_year = year_full % TWO_DIGIT_YEAR_MODULUS;
                const char *month_name = MONTH_NAMES[utc_calendar.tm_mon % (int)MONTHS_PER_YEAR];
                if (granularity == 0u) {
                    snprintf(candidate.key, sizeof(candidate.key), "y:%d", year_full);
                    snprintf(candidate.primary, sizeof(candidate.primary), "%d", year_full);
                    copy_text_bounded(candidate.short_label, sizeof(candidate.short_label),
                                      candidate.primary);
                } else if (granularity == 1u) {
                    snprintf(candidate.key, sizeof(candidate.key), "m:%d-%d", year_full,
                             utc_calendar.tm_mon);
                    copy_text_bounded(candidate.primary, sizeof(candidate.primary), month_name);
                    snprintf(candidate.sub_label, sizeof(candidate.sub_label), "%d", year_full);
                    snprintf(candidate.short_label, sizeof(candidate.short_label),
                             "%s \xE2\x80\x99%02d", month_name, short_year);
                } else {
                    snprintf(candidate.key, sizeof(candidate.key), "d:%d-%d-%d", year_full,
                             utc_calendar.tm_mon, utc_calendar.tm_mday);
                    snprintf(candidate.primary, sizeof(candidate.primary), "%d", utc_calendar.tm_mday);
                    snprintf(candidate.sub_label, sizeof(candidate.sub_label), "%s \xE2\x80\x99%02d",
                             month_name, short_year);
                    snprintf(candidate.short_label, sizeof(candidate.short_label), "%s %d",
                             month_name, utc_calendar.tm_mday);
                }
            }
        } else {
            char letter = normalize_anchor_letter(title);
            candidate.is_favorite = is_liked_sort && is_favorite;
            snprintf(candidate.key, sizeof(candidate.key), "%s:%c",
                     candidate.is_favorite ? "liked" : "alpha", letter);
            candidate.primary[0] = letter;
            candidate.primary[1] = '\0';
            candidate.short_label[0] = letter;
            candidate.short_label[1] = '\0';
        }

        if (!has_anchor_key(anchors_out, anchor_count, candidate.key)) {
            anchors_out[anchor_count++] = candidate;
        }
        item_index++;
    }

    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database->mutex);
    return anchor_count;
}

bool library_db_write_context_m3u(struct library_db *database,
                                  const struct library_db_collection *collection,
                                  uint32_t start_offset, FILE *output, uint32_t *written_out) {
    if (database == NULL || database->handle == NULL || collection == NULL || output == NULL) {
        return false;
    }
    if (written_out != NULL) {
        *written_out = 0u;
    }

    const char *sql = NULL;
    bool bind_context = false;
    switch (collection->kind) {
        case LIBRARY_DB_COLLECTION_TRACKS_ALL:
            sql = "SELECT path FROM tracks ORDER BY title_sort ASC, id ASC LIMIT -1 OFFSET ?2;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_FAVORITES:
            sql = "SELECT path FROM tracks WHERE is_favorite = 1 "
                  "ORDER BY title_sort ASC, id ASC LIMIT -1 OFFSET ?2;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ALBUM:
            bind_context = true;
            sql = "SELECT path FROM tracks WHERE album_id = ?1 "
                  "ORDER BY disc_number ASC, "
                  "CASE WHEN track_number > 0 THEN track_number ELSE 9999 END ASC, "
                  "title_sort ASC, id ASC LIMIT -1 OFFSET ?2;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_ARTIST:
            bind_context = true;
            sql = "SELECT path FROM tracks WHERE artist_id = ?1 "
                  "ORDER BY title_sort ASC, id ASC LIMIT -1 OFFSET ?2;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_GENRE:
            bind_context = true;
            sql = "SELECT t.path FROM track_genres tg JOIN tracks t ON t.id = tg.track_id "
                  "WHERE tg.genre_id = ?1 ORDER BY t.title_sort ASC, t.id ASC LIMIT -1 OFFSET ?2;";
            break;
        case LIBRARY_DB_COLLECTION_TRACKS_PLAYLIST:
            bind_context = true;
            sql = "SELECT t.path FROM playlist_tracks pt JOIN tracks t ON t.id = pt.track_id "
                  "WHERE pt.playlist_id = ?1 ORDER BY pt.position ASC LIMIT -1 OFFSET ?2;";
            break;
        default:
            return false;
    }

    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle, sql, -1, &statement, NULL) == SQLITE_OK) {
        if (bind_context) {
            sqlite3_bind_int64(statement, 1, collection->context_id);
        }
        sqlite3_bind_int64(statement, 2, (sqlite3_int64)start_offset);
        uint32_t written = 0u;
        ok = true;
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const char *path = (const char *)sqlite3_column_text(statement, 0);
            if (path != NULL && fprintf(output, "%s\n", path) < 0) {
                ok = false;
                break;
            }
            written++;
        }
        if (written_out != NULL) {
            *written_out = written;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_write_playlist_shuffled_m3u(struct library_db *database, int64_t playlist_id,
                                            FILE *output, uint32_t *written_out) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0 || output == NULL) {
        return false;
    }
    if (written_out != NULL) {
        *written_out = 0u;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT t.path FROM playlist_tracks pt JOIN tracks t ON t.id = pt.track_id "
            "WHERE pt.playlist_id = ?1 ORDER BY RANDOM();",
            -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, playlist_id);
        uint32_t written = 0u;
        ok = true;
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const char *path = (const char *)sqlite3_column_text(statement, 0);
            if (path != NULL && fprintf(output, "%s\n", path) < 0) {
                ok = false;
                break;
            }
            written++;
        }
        if (written_out != NULL) {
            *written_out = written;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

uint32_t library_db_count_pending_covers(struct library_db *database) {
    if (database == NULL || database->handle == NULL) {
        return 0u;
    }
    pthread_mutex_lock(&database->mutex);
    uint32_t count = query_single_count(
        database->handle, "SELECT COUNT(*) FROM albums WHERE cover_cache_status = 0;");
    pthread_mutex_unlock(&database->mutex);
    return count;
}

uint32_t library_db_query_pending_covers(struct library_db *database,
                                         struct library_db_cover_job *jobs_out, uint32_t capacity) {
    if (database == NULL || database->handle == NULL || jobs_out == NULL || capacity == 0u) {
        return 0u;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    uint32_t count = 0u;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT id, album_uid, cover_source_kind, cover_data_offset, cover_data_length, "
            "COALESCE(cover_path, '') FROM albums "
            "WHERE cover_cache_status = 0 ORDER BY title_sort ASC, id ASC LIMIT ?1;",
            -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int(statement, 1, (int)capacity);
        while (count < capacity && sqlite3_step(statement) == SQLITE_ROW) {
            struct library_db_cover_job *job = &jobs_out[count++];
            memset(job, 0, sizeof(*job));
            job->album_id = sqlite3_column_int64(statement, 0);
            job->album_uid = (uint64_t)sqlite3_column_int64(statement, 1);
            job->cover_source_kind = (uint8_t)sqlite3_column_int(statement, 2);
            job->data_offset = (uint32_t)sqlite3_column_int64(statement, 3);
            job->data_length = (uint32_t)sqlite3_column_int64(statement, 4);
            copy_text_bounded(job->source_path, sizeof(job->source_path),
                              (const char *)sqlite3_column_text(statement, 5));
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return count;
}

bool library_db_get_album_cover_job(struct library_db *database, int64_t album_id,
                                    struct library_db_cover_job *job_out) {
    if (database == NULL || database->handle == NULL || album_id <= 0 || job_out == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT id, album_uid, cover_source_kind, cover_data_offset, cover_data_length, "
            "COALESCE(cover_path, '') FROM albums WHERE id = ?1;",
            -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, album_id);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            memset(job_out, 0, sizeof(*job_out));
            job_out->album_id = sqlite3_column_int64(statement, 0);
            job_out->album_uid = (uint64_t)sqlite3_column_int64(statement, 1);
            job_out->cover_source_kind = (uint8_t)sqlite3_column_int(statement, 2);
            job_out->data_offset = (uint32_t)sqlite3_column_int64(statement, 3);
            job_out->data_length = (uint32_t)sqlite3_column_int64(statement, 4);
            copy_text_bounded(job_out->source_path, sizeof(job_out->source_path),
                              (const char *)sqlite3_column_text(statement, 5));
            found = true;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

bool library_db_set_cover_status(struct library_db *database, int64_t album_id,
                                 enum library_db_cover_status status) {
    if (database == NULL || database->handle == NULL || album_id <= 0) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle,
                           "UPDATE albums SET cover_cache_status = ?1 WHERE id = ?2;", -1,
                           &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int(statement, 1, (int)status);
        sqlite3_bind_int64(statement, 2, album_id);
        ok = (sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(database->handle) > 0);
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_mark_cover_statuses_batch(struct library_db *database, const int64_t *album_ids,
                                          const uint8_t *statuses, uint32_t count) {
    if (database == NULL || database->handle == NULL) {
        return false;
    }
    if (count == 0u || album_ids == NULL || statuses == NULL) {
        return true;
    }
    pthread_mutex_lock(&database->mutex);
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }
    sqlite3_stmt *statement = NULL;
    bool ok = (sqlite3_prepare_v2(database->handle,
                                  "UPDATE albums SET cover_cache_status = ?1 WHERE id = ?2;", -1,
                                  &statement, NULL) == SQLITE_OK);
    if (ok) {
        for (uint32_t index = 0u; index < count; index++) {
            sqlite3_reset(statement);
            sqlite3_bind_int(statement, 1, (int)statuses[index]);
            sqlite3_bind_int64(statement, 2, album_ids[index]);
            if (sqlite3_step(statement) != SQLITE_DONE) {
                ok = false;
                break;
            }
        }
        sqlite3_finalize(statement);
    }
    if (ok) {
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_apply_sidecar_cover(struct library_db *database, const char *directory_path,
                                    const char *cover_path, int64_t mtime_seconds,
                                    uint64_t file_size_bytes) {
    if (database == NULL || database->handle == NULL || directory_path == NULL ||
        directory_path[0] == '\0') {
        return false;
    }

    char prefix[LIBRARY_DB_PATH_BYTES + 4u];
    size_t directory_length = strlen(directory_path);
    snprintf(prefix, sizeof(prefix), "%s/%%", directory_path);
    int prefix_char_count = (int)(directory_length + 2u);

    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *select_stmt = NULL;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT DISTINCT a.id, a.cover_source_kind, COALESCE(a.cover_path, ''), "
            "a.cover_source_mtime, a.cover_source_size "
            "FROM albums a JOIN tracks t ON t.album_id = a.id "
            "WHERE t.path LIKE ?1 AND substr(t.path, ?2) NOT LIKE '%/%';",
            -1, &select_stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }
    sqlite3_bind_text(select_stmt, 1, prefix, -1, SQLITE_STATIC);
    sqlite3_bind_int(select_stmt, 2, prefix_char_count);

    int64_t album_ids[64];
    uint8_t current_kinds[64];
    bool needs_update[64];
    uint32_t match_count = 0u;

    while (match_count < 64u && sqlite3_step(select_stmt) == SQLITE_ROW) {
        int64_t album_id = sqlite3_column_int64(select_stmt, 0);
        uint8_t current_kind = (uint8_t)sqlite3_column_int(select_stmt, 1);
        const char *current_path = (const char *)sqlite3_column_text(select_stmt, 2);
        int64_t current_mtime = sqlite3_column_int64(select_stmt, 3);
        uint64_t current_size = (uint64_t)sqlite3_column_int64(select_stmt, 4);

        bool dirty = false;
        if (cover_path != NULL && cover_path[0] != '\0') {
            if (current_kind != LIBRARY_COVER_SIDECAR || current_path == NULL ||
                strcmp(current_path, cover_path) != 0 || current_size != file_size_bytes ||
                llabs(current_mtime - mtime_seconds) > FAT32_MTIME_TOLERANCE_SECONDS) {
                dirty = true;
            }
        } else if (current_kind == LIBRARY_COVER_SIDECAR) {
            dirty = true;
        }
        album_ids[match_count] = album_id;
        current_kinds[match_count] = current_kind;
        needs_update[match_count] = dirty;
        match_count++;
    }
    sqlite3_finalize(select_stmt);

    for (uint32_t index = 0u; index < match_count; index++) {
        if (!needs_update[index]) {
            continue;
        }
        sqlite3_stmt *update_stmt = NULL;
        if (cover_path != NULL && cover_path[0] != '\0') {
            if (sqlite3_prepare_v2(
                    database->handle,
                    "UPDATE albums SET cover_source_kind = ?1, cover_path = ?2, "
                    "cover_data_offset = 0, cover_data_length = 0, cover_source_mtime = ?3, "
                    "cover_source_size = ?4, cover_cache_status = ?5 WHERE id = ?6;",
                    -1, &update_stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int(update_stmt, 1, LIBRARY_COVER_SIDECAR);
                sqlite3_bind_text(update_stmt, 2, cover_path, -1, SQLITE_STATIC);
                sqlite3_bind_int64(update_stmt, 3, mtime_seconds);
                sqlite3_bind_int64(update_stmt, 4, (sqlite3_int64)file_size_bytes);
                sqlite3_bind_int(update_stmt, 5, LIBRARY_DB_COVER_PENDING);
                sqlite3_bind_int64(update_stmt, 6, album_ids[index]);
                (void)sqlite3_step(update_stmt);
                sqlite3_finalize(update_stmt);
            }
        } else if (current_kinds[index] == LIBRARY_COVER_SIDECAR) {
            if (sqlite3_prepare_v2(
                    database->handle,
                    "UPDATE albums SET cover_source_kind = ?1, cover_path = NULL, "
                    "cover_data_offset = 0, cover_data_length = 0, cover_source_mtime = 0, "
                    "cover_source_size = 0, cover_cache_status = ?2 WHERE id = ?3;",
                    -1, &update_stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int(update_stmt, 1, LIBRARY_COVER_NONE);
                sqlite3_bind_int(update_stmt, 2, LIBRARY_DB_COVER_NONE);
                sqlite3_bind_int64(update_stmt, 3, album_ids[index]);
                (void)sqlite3_step(update_stmt);
                sqlite3_finalize(update_stmt);
            }
        }
    }

    pthread_mutex_unlock(&database->mutex);
    return true;
}

static bool fill_track_details_from_stmt(sqlite3_stmt *statement,
                                         struct library_db_track_details *details_out) {
    if (sqlite3_step(statement) != SQLITE_ROW) {
        return false;
    }
    memset(details_out, 0, sizeof(*details_out));
    details_out->track_id = sqlite3_column_int64(statement, 0);
    details_out->album_id = sqlite3_column_int64(statement, 1);
    details_out->album_uid = (uint64_t)sqlite3_column_int64(statement, 2);
    details_out->format_kind = (uint8_t)sqlite3_column_int(statement, 3);
    details_out->motif_id = (uint8_t)sqlite3_column_int(statement, 4);
    details_out->cover_source_kind = (uint8_t)sqlite3_column_int(statement, 5);
    details_out->cover_cache_status = (uint8_t)sqlite3_column_int(statement, 6);
    details_out->is_favorite = (sqlite3_column_int(statement, 7) != 0);
    details_out->year = (uint16_t)sqlite3_column_int(statement, 8);
    details_out->disc_number = (uint16_t)sqlite3_column_int(statement, 9);
    details_out->track_number = (uint16_t)sqlite3_column_int(statement, 10);
    details_out->album_track_count = (uint32_t)sqlite3_column_int(statement, 11);
    details_out->duration_seconds = (uint32_t)sqlite3_column_int(statement, 12);
    details_out->file_size_bytes = (uint64_t)sqlite3_column_int64(statement, 13);
    const char *title = (const char *)sqlite3_column_text(statement, 14);
    const char *artist = (const char *)sqlite3_column_text(statement, 15);
    const char *album = (const char *)sqlite3_column_text(statement, 16);
    const char *genre = (const char *)sqlite3_column_text(statement, 17);
    const char *path = (const char *)sqlite3_column_text(statement, 18);
    copy_text_bounded(details_out->title, sizeof(details_out->title), title != NULL ? title : "");
    copy_text_bounded(details_out->artist, sizeof(details_out->artist),
                      artist != NULL ? artist : "");
    copy_text_bounded(details_out->album, sizeof(details_out->album), album != NULL ? album : "");
    copy_text_bounded(details_out->genre, sizeof(details_out->genre), genre != NULL ? genre : "");
    copy_text_bounded(details_out->path, sizeof(details_out->path), path != NULL ? path : "");
    return true;
}

#define TRACK_DETAILS_SELECT_COLS \
    "SELECT t.id, t.album_id, a.album_uid, t.format_kind, a.motif_id, " \
    "a.cover_source_kind, a.cover_cache_status, t.is_favorite, a.year, " \
    "t.disc_number, t.track_number, a.track_count, t.duration_seconds, " \
    "t.file_size_bytes, t.title, t.artist_name, a.title, t.genre_raw, t.path " \
    "FROM tracks t JOIN albums a ON a.id = t.album_id "

bool library_db_get_track_details(struct library_db *database, int64_t track_id,
                                  struct library_db_track_details *details_out) {
    if (database == NULL || database->handle == NULL || track_id <= 0 || details_out == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(database->handle, TRACK_DETAILS_SELECT_COLS "WHERE t.id = ?1;", -1,
                           &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, track_id);
        found = fill_track_details_from_stmt(statement, details_out);
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

bool library_db_get_track_details_by_path(struct library_db *database, const char *path,
                                          struct library_db_track_details *details_out) {
    if (database == NULL || database->handle == NULL || path == NULL || path[0] == '\0' ||
        details_out == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(database->handle, TRACK_DETAILS_SELECT_COLS "WHERE t.path = ?1;", -1,
                           &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, path, -1, SQLITE_STATIC);
        found = fill_track_details_from_stmt(statement, details_out);
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

static const char *collection_ordered_track_ids_sql(sqlite3 *handle,
                                                    const struct library_db_collection *collection,
                                                    bool *needs_context_id_out) {
    *needs_context_id_out = false;
    switch (collection->kind) {
        case LIBRARY_DB_COLLECTION_TRACKS_ALL:
            return "SELECT id AS track_id FROM tracks ORDER BY title_sort ASC, id ASC";
        case LIBRARY_DB_COLLECTION_TRACKS_FAVORITES:
            return "SELECT id AS track_id FROM tracks WHERE is_favorite = 1 "
                   "ORDER BY title_sort ASC, id ASC";
        case LIBRARY_DB_COLLECTION_TRACKS_ALBUM:
            *needs_context_id_out = true;
            return "SELECT id AS track_id FROM tracks WHERE album_id = ?1 "
                   "ORDER BY disc_number ASC, "
                   "CASE WHEN track_number > 0 THEN track_number ELSE 9999 END ASC, "
                   "title_sort ASC, id ASC";
        case LIBRARY_DB_COLLECTION_TRACKS_ARTIST:
            *needs_context_id_out = true;
            return "SELECT id AS track_id FROM tracks WHERE artist_id = ?1 "
                   "ORDER BY title_sort ASC, id ASC";
        case LIBRARY_DB_COLLECTION_TRACKS_GENRE:
            *needs_context_id_out = true;
            return "SELECT t.id AS track_id FROM track_genres tg JOIN tracks t ON t.id = tg.track_id "
                   "WHERE tg.genre_id = ?1 ORDER BY t.title_sort ASC, t.id ASC";
        case LIBRARY_DB_COLLECTION_TRACKS_PLAYLIST: {
            *needs_context_id_out = true;
            enum library_sort_mode pl_sort =
                (handle != NULL) ? get_playlist_sort_mode_locked(handle, collection->context_id)
                                 : LIBRARY_SORT_OLDEST;
            switch (pl_sort) {
                case LIBRARY_SORT_ALPHABETICAL:
                    return "SELECT t.id AS track_id FROM playlist_tracks pt "
                           "JOIN tracks t ON t.id = pt.track_id "
                           "WHERE pt.playlist_id = ?1 ORDER BY t.title_sort ASC, t.id ASC";
                case LIBRARY_SORT_REVERSE_ALPHABETICAL:
                    return "SELECT t.id AS track_id FROM playlist_tracks pt "
                           "JOIN tracks t ON t.id = pt.track_id "
                           "WHERE pt.playlist_id = ?1 ORDER BY t.title_sort DESC, t.id DESC";
                case LIBRARY_SORT_LIKED_FIRST:
                    return "SELECT t.id AS track_id FROM playlist_tracks pt "
                           "JOIN tracks t ON t.id = pt.track_id "
                           "WHERE pt.playlist_id = ?1 "
                           "ORDER BY t.is_favorite DESC, t.title_sort ASC, t.id ASC";
                case LIBRARY_SORT_RECENT:
                    return "SELECT t.id AS track_id FROM playlist_tracks pt "
                           "JOIN tracks t ON t.id = pt.track_id "
                           "WHERE pt.playlist_id = ?1 ORDER BY pt.position DESC";
                case LIBRARY_SORT_OLDEST:
                default:
                    return "SELECT t.id AS track_id FROM playlist_tracks pt "
                           "JOIN tracks t ON t.id = pt.track_id "
                           "WHERE pt.playlist_id = ?1 ORDER BY pt.position ASC";
            }
        }
        default:
            return NULL;
    }
}

static uint32_t query_queue_count_locked(sqlite3 *handle) {
    sqlite3_stmt *statement = NULL;
    uint32_t count = 0u;
    if (sqlite3_prepare_v2(handle, "SELECT COUNT(*) FROM playback_queue;", -1, &statement, NULL) ==
        SQLITE_OK) {
        if (sqlite3_step(statement) == SQLITE_ROW) {
            count = (uint32_t)sqlite3_column_int(statement, 0);
        }
        sqlite3_finalize(statement);
    }
    return count;
}

static bool find_queue_slot_by_track_id_locked(sqlite3 *handle, int64_t track_id,
                                               uint32_t *slot_out) {
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(handle, "SELECT slot FROM playback_queue WHERE track_id = ?1 LIMIT 1;",
                           -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, track_id);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            *slot_out = (uint32_t)sqlite3_column_int(statement, 0);
            found = true;
        }
        sqlite3_finalize(statement);
    }
    return found;
}

static bool compact_playback_queue_locked(sqlite3 *handle, uint32_t *total_out) {
    if (!execute_sql(handle, "CREATE TEMP TABLE IF NOT EXISTS _pq_compact (track_id INTEGER NOT NULL);"
                             "DELETE FROM _pq_compact;"
                             "INSERT INTO _pq_compact(track_id) "
                             "SELECT track_id FROM playback_queue ORDER BY slot ASC;"
                             "DELETE FROM playback_queue;"
                             "INSERT INTO playback_queue(slot, track_id) "
                             "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM _pq_compact;"
                             "DELETE FROM _pq_compact;")) {
        return false;
    }
    if (total_out != NULL) {
        *total_out = query_queue_count_locked(handle);
    }
    return true;
}

bool library_db_build_playback_queue(struct library_db *database,
                                     const struct library_db_collection *collection,
                                     int64_t anchor_track_id, bool shuffle, uint32_t *slot_out,
                                     uint32_t *total_out) {
    if (database == NULL || database->handle == NULL || collection == NULL) {
        return false;
    }

    pthread_mutex_lock(&database->mutex);
    bool needs_context = false;
    const char *base_sql =
        collection_ordered_track_ids_sql(database->handle, collection, &needs_context);
    if (base_sql == NULL) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    bool ok = execute_sql(database->handle, "DELETE FROM playback_queue;");
    if (ok) {
        char sql[768];
        if (shuffle && anchor_track_id > 0) {
            snprintf(sql, sizeof(sql),
                     "INSERT INTO playback_queue(slot, track_id) "
                     "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM ("
                     "  SELECT track_id FROM (%s) "
                     "  ORDER BY (CASE WHEN track_id = ?2 THEN 0 ELSE 1 END) ASC, RANDOM()"
                     ");",
                     base_sql);
        } else if (shuffle) {
            snprintf(sql, sizeof(sql),
                     "INSERT INTO playback_queue(slot, track_id) "
                     "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM ("
                     "  SELECT track_id FROM (%s) ORDER BY RANDOM()"
                     ");",
                     base_sql);
        } else {
            snprintf(sql, sizeof(sql),
                     "INSERT INTO playback_queue(slot, track_id) "
                     "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM (%s);",
                     base_sql);
        }

        sqlite3_stmt *statement = NULL;
        if (sqlite3_prepare_v2(database->handle, sql, -1, &statement, NULL) == SQLITE_OK) {
            if (needs_context) {
                sqlite3_bind_int64(statement, 1, collection->context_id);
            }
            if (shuffle && anchor_track_id > 0) {
                sqlite3_bind_int64(statement, 2, anchor_track_id);
            }
            ok = (sqlite3_step(statement) == SQLITE_DONE);
            sqlite3_finalize(statement);
        } else {
            ok = false;
        }
    }

    uint32_t total = 0u;
    uint32_t found_slot = 0u;
    if (ok) {
        total = query_queue_count_locked(database->handle);
        if (anchor_track_id > 0) {
            (void)find_queue_slot_by_track_id_locked(database->handle, anchor_track_id,
                                                     &found_slot);
        }
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);

    if (ok) {
        if (slot_out != NULL) {
            *slot_out = found_slot;
        }
        if (total_out != NULL) {
            *total_out = total;
        }
    }
    return ok;
}

bool library_db_reshuffle_playback_queue(struct library_db *database, int64_t anchor_track_id,
                                         int64_t avoid_first_track_id, uint32_t *total_out) {
    if (database == NULL || database->handle == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    uint32_t total = query_queue_count_locked(database->handle);
    bool ok = true;
    if (total > 1u) {
        if (!execute_sql(database->handle,
                         "CREATE TEMP TABLE IF NOT EXISTS _pq_shuf (track_id INTEGER NOT NULL);"
                         "DELETE FROM _pq_shuf;"
                         "INSERT INTO _pq_shuf(track_id) SELECT track_id FROM playback_queue;"
                         "DELETE FROM playback_queue;")) {
            ok = false;
        } else {
            sqlite3_stmt *statement = NULL;
            const char *sql = NULL;
            if (anchor_track_id > 0) {
                sql = "INSERT INTO playback_queue(slot, track_id) "
                      "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM ("
                      "  SELECT track_id FROM _pq_shuf "
                      "  ORDER BY (CASE WHEN track_id = ?1 THEN 0 ELSE 1 END) ASC, RANDOM()"
                      ");";
            } else if (avoid_first_track_id > 0) {
                sql = "INSERT INTO playback_queue(slot, track_id) "
                      "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM ("
                      "  SELECT track_id FROM _pq_shuf "
                      "  ORDER BY (CASE WHEN track_id = ?1 THEN 1 ELSE 0 END) ASC, RANDOM()"
                      ");";
            } else {
                sql = "INSERT INTO playback_queue(slot, track_id) "
                      "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM ("
                      "  SELECT track_id FROM _pq_shuf ORDER BY RANDOM()"
                      ");";
            }
            if (sqlite3_prepare_v2(database->handle, sql, -1, &statement, NULL) == SQLITE_OK) {
                if (anchor_track_id > 0) {
                    sqlite3_bind_int64(statement, 1, anchor_track_id);
                } else if (avoid_first_track_id > 0) {
                    sqlite3_bind_int64(statement, 1, avoid_first_track_id);
                }
                ok = (sqlite3_step(statement) == SQLITE_DONE);
                sqlite3_finalize(statement);
            } else {
                ok = false;
            }
            (void)execute_sql(database->handle, "DELETE FROM _pq_shuf;");
        }
    }

    if (ok) {
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);

    if (ok && total_out != NULL) {
        *total_out = total;
    }
    return ok;
}

bool library_db_restore_playback_queue_order(struct library_db *database,
                                             const struct library_db_collection *collection,
                                             int64_t active_track_id, bool ephemeral_active,
                                             uint32_t *slot_out, uint32_t *total_out) {
    uint32_t slot = 0u;
    uint32_t total = 0u;
    if (!library_db_build_playback_queue(database, collection, active_track_id, false, &slot,
                                         &total)) {
        return false;
    }
    if (ephemeral_active && active_track_id > 0) {
        pthread_mutex_lock(&database->mutex);
        uint32_t existing_slot = 0u;
        if (!find_queue_slot_by_track_id_locked(database->handle, active_track_id,
                                                &existing_slot)) {
            if (execute_sql(database->handle,
                            "BEGIN IMMEDIATE;"
                            "UPDATE playback_queue SET slot = slot + 1;")) {
                sqlite3_stmt *insert_stmt = NULL;
                bool ok = (sqlite3_prepare_v2(database->handle,
                                              "INSERT INTO playback_queue(slot, track_id) "
                                              "VALUES(0, ?1);",
                                              -1, &insert_stmt, NULL) == SQLITE_OK);
                if (ok) {
                    sqlite3_bind_int64(insert_stmt, 1, active_track_id);
                    ok = (sqlite3_step(insert_stmt) == SQLITE_DONE);
                    sqlite3_finalize(insert_stmt);
                }
                if (ok) {
                    (void)execute_sql(database->handle, "COMMIT;");
                    slot = 0u;
                    total++;
                } else {
                    (void)execute_sql(database->handle, "ROLLBACK;");
                }
            }
        } else {
            slot = existing_slot;
        }
        pthread_mutex_unlock(&database->mutex);
    }
    if (slot_out != NULL) {
        *slot_out = slot;
    }
    if (total_out != NULL) {
        *total_out = total;
    }
    return true;
}

uint32_t library_db_playback_queue_count(struct library_db *database) {
    if (database == NULL || database->handle == NULL) {
        return 0u;
    }
    pthread_mutex_lock(&database->mutex);
    uint32_t count = query_queue_count_locked(database->handle);
    pthread_mutex_unlock(&database->mutex);
    return count;
}

bool library_db_get_queue_track(struct library_db *database, uint32_t slot,
                                struct library_db_track_details *details_out) {
    if (database == NULL || database->handle == NULL || details_out == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(database->handle,
                           TRACK_DETAILS_SELECT_COLS
                           "JOIN playback_queue pq ON pq.track_id = t.id WHERE pq.slot = ?1;",
                           -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int(statement, 1, (int)slot);
        found = fill_track_details_from_stmt(statement, details_out);
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

bool library_db_find_queue_slot_by_path(struct library_db *database, const char *path,
                                        uint32_t *slot_out) {
    if (database == NULL || database->handle == NULL || path == NULL || path[0] == '\0' ||
        slot_out == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT pq.slot FROM playback_queue pq "
                           "JOIN tracks t ON t.id = pq.track_id WHERE t.path = ?1 LIMIT 1;",
                           -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, path, -1, SQLITE_STATIC);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            *slot_out = (uint32_t)sqlite3_column_int(statement, 0);
            found = true;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return found;
}

uint32_t library_db_fetch_queue_window(struct library_db *database, uint32_t offset, uint32_t limit,
                                       struct library_db_row *rows_out) {
    if (database == NULL || database->handle == NULL || rows_out == NULL || limit == 0u) {
        return 0u;
    }
    if (limit > LIBRARY_DB_MAX_WINDOW_ROWS) {
        limit = LIBRARY_DB_MAX_WINDOW_ROWS;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    uint32_t row_count = 0u;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT t.id, a.album_uid, t.album_id, t.added_at_seconds, 1, t.duration_seconds, "
            "a.year, t.track_number, t.disc_number, a.motif_id, a.cover_source_kind, "
            "a.cover_cache_status, t.is_favorite, t.title, t.artist_name || ' · ' || a.title "
            "FROM playback_queue pq "
            "JOIN tracks t ON t.id = pq.track_id "
            "JOIN albums a ON a.id = t.album_id "
            "ORDER BY pq.slot ASC LIMIT ?1 OFFSET ?2;",
            -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int(statement, 1, (int)limit);
        sqlite3_bind_int(statement, 2, (int)offset);
        while (row_count < limit && sqlite3_step(statement) == SQLITE_ROW) {
            struct library_db_row *row = &rows_out[row_count];
            memset(row, 0, sizeof(*row));
            row->id = sqlite3_column_int64(statement, 0);
            row->uid = (uint64_t)sqlite3_column_int64(statement, 1);
            row->album_id = sqlite3_column_int64(statement, 2);
            row->added_at_seconds = sqlite3_column_int64(statement, 3);
            row->count = (uint32_t)sqlite3_column_int(statement, 4);
            row->duration_seconds = (uint32_t)sqlite3_column_int(statement, 5);
            row->year = (uint16_t)sqlite3_column_int(statement, 6);
            row->track_number = (uint16_t)sqlite3_column_int(statement, 7);
            row->disc_number = (uint16_t)sqlite3_column_int(statement, 8);
            row->motif_id = (uint8_t)sqlite3_column_int(statement, 9);
            row->cover_source_kind = (uint8_t)sqlite3_column_int(statement, 10);
            row->cover_cache_status = (uint8_t)sqlite3_column_int(statement, 11);
            row->is_favorite = (sqlite3_column_int(statement, 12) != 0);
            const char *title = (const char *)sqlite3_column_text(statement, 13);
            const char *subtitle = (const char *)sqlite3_column_text(statement, 14);
            copy_text_bounded(row->title, sizeof(row->title), title != NULL ? title : "");
            copy_text_bounded(row->subtitle, sizeof(row->subtitle),
                              subtitle != NULL ? subtitle : "");
            row_count++;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return row_count;
}

bool library_db_write_queue_slice_m3u(struct library_db *database, uint32_t start_slot,
                                      uint32_t max_tracks, FILE *output, uint32_t *written_out) {
    if (database == NULL || database->handle == NULL || output == NULL || max_tracks == 0u) {
        return false;
    }
    if (written_out != NULL) {
        *written_out = 0u;
    }
    pthread_mutex_lock(&database->mutex);
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT t.path FROM playback_queue pq "
                           "JOIN tracks t ON t.id = pq.track_id "
                           "WHERE pq.slot >= ?1 ORDER BY pq.slot ASC LIMIT ?2;",
                           -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int(statement, 1, (int)start_slot);
        sqlite3_bind_int(statement, 2, (int)max_tracks);
        uint32_t written = 0u;
        ok = true;
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const char *path = (const char *)sqlite3_column_text(statement, 0);
            if (path != NULL && fprintf(output, "%s\n", path) < 0) {
                ok = false;
                break;
            }
            written++;
        }
        if (written_out != NULL) {
            *written_out = written;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_reconcile_playback_queue(struct library_db *database,
                                         const struct library_db_collection *collection,
                                         int64_t active_track_id, bool shuffle_enabled,
                                         uint32_t *slot_out, uint32_t *total_out,
                                         bool *active_became_ephemeral_out) {
    if (database == NULL || database->handle == NULL || collection == NULL) {
        return false;
    }
    if (active_became_ephemeral_out != NULL) {
        *active_became_ephemeral_out = false;
    }

    pthread_mutex_lock(&database->mutex);
    bool needs_context = false;
    const char *base_sql =
        collection_ordered_track_ids_sql(database->handle, collection, &needs_context);
    if (base_sql == NULL) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    bool ok = execute_sql(database->handle,
                          "CREATE TEMP TABLE IF NOT EXISTS _pq_target (track_id INTEGER PRIMARY KEY);"
                          "DELETE FROM _pq_target;");
    if (ok) {
        char insert_sql[512];
        snprintf(insert_sql, sizeof(insert_sql),
                 "INSERT OR IGNORE INTO _pq_target(track_id) SELECT track_id FROM (%s);",
                 base_sql);
        sqlite3_stmt *statement = NULL;
        if (sqlite3_prepare_v2(database->handle, insert_sql, -1, &statement, NULL) == SQLITE_OK) {
            if (needs_context) {
                sqlite3_bind_int64(statement, 1, collection->context_id);
            }
            ok = (sqlite3_step(statement) == SQLITE_DONE);
            sqlite3_finalize(statement);
        } else {
            ok = false;
        }
    }

    bool active_in_target = false;
    if (ok && active_track_id > 0) {
        sqlite3_stmt *check_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle,
                               "SELECT 1 FROM _pq_target WHERE track_id = ?1 LIMIT 1;", -1,
                               &check_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(check_stmt, 1, active_track_id);
            active_in_target = (sqlite3_step(check_stmt) == SQLITE_ROW);
            sqlite3_finalize(check_stmt);
        }
        if (active_became_ephemeral_out != NULL) {
            *active_became_ephemeral_out = !active_in_target;
        }
    }

    if (ok) {
        if (shuffle_enabled) {
            sqlite3_stmt *del_stmt = NULL;
            if (sqlite3_prepare_v2(database->handle,
                                   "DELETE FROM playback_queue "
                                   "WHERE track_id != ?1 "
                                   "AND track_id NOT IN (SELECT track_id FROM _pq_target);",
                                   -1, &del_stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(del_stmt, 1, active_track_id);
                ok = (sqlite3_step(del_stmt) == SQLITE_DONE);
                sqlite3_finalize(del_stmt);
            } else {
                ok = false;
            }
            if (ok) {
                ok = compact_playback_queue_locked(database->handle, NULL);
            }
            if (ok) {
                ok = execute_sql(
                    database->handle,
                    "INSERT INTO playback_queue(slot, track_id) "
                    "SELECT COALESCE((SELECT MAX(slot) + 1 FROM playback_queue), 0) "
                    "+ (ROW_NUMBER() OVER () - 1), t.track_id "
                    "FROM _pq_target t "
                    "WHERE t.track_id NOT IN (SELECT track_id FROM playback_queue);");
            }
        } else {
            ok = execute_sql(database->handle, "DELETE FROM playback_queue;");
            if (ok) {
                char rebuild_sql[512];
                snprintf(rebuild_sql, sizeof(rebuild_sql),
                         "INSERT INTO playback_queue(slot, track_id) "
                         "SELECT (ROW_NUMBER() OVER () - 1), track_id FROM (%s);",
                         base_sql);
                sqlite3_stmt *statement = NULL;
                if (sqlite3_prepare_v2(database->handle, rebuild_sql, -1, &statement, NULL) ==
                    SQLITE_OK) {
                    if (needs_context) {
                        sqlite3_bind_int64(statement, 1, collection->context_id);
                    }
                    ok = (sqlite3_step(statement) == SQLITE_DONE);
                    sqlite3_finalize(statement);
                } else {
                    ok = false;
                }
            }
            if (ok && active_track_id > 0 && !active_in_target) {
                ok = execute_sql(database->handle, "UPDATE playback_queue SET slot = slot + 1;");
                if (ok) {
                    sqlite3_stmt *ephem_stmt = NULL;
                    if (sqlite3_prepare_v2(database->handle,
                                           "INSERT INTO playback_queue(slot, track_id) "
                                           "VALUES(0, ?1);",
                                           -1, &ephem_stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_int64(ephem_stmt, 1, active_track_id);
                        ok = (sqlite3_step(ephem_stmt) == SQLITE_DONE);
                        sqlite3_finalize(ephem_stmt);
                    } else {
                        ok = false;
                    }
                }
            }
        }
    }

    (void)execute_sql(database->handle, "DELETE FROM _pq_target;");
    uint32_t total = 0u;
    uint32_t found_slot = 0u;
    if (ok) {
        total = query_queue_count_locked(database->handle);
        if (active_track_id > 0) {
            (void)find_queue_slot_by_track_id_locked(database->handle, active_track_id,
                                                     &found_slot);
        }
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);

    if (ok) {
        if (slot_out != NULL) {
            *slot_out = found_slot;
        }
        if (total_out != NULL) {
            *total_out = total;
        }
    }
    return ok;
}

bool library_db_drop_queue_slot(struct library_db *database, uint32_t slot, uint32_t *total_out) {
    if (database == NULL || database->handle == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }
    sqlite3_stmt *statement = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle, "DELETE FROM playback_queue WHERE slot = ?1;", -1,
                           &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int(statement, 1, (int)slot);
        ok = (sqlite3_step(statement) == SQLITE_DONE);
        sqlite3_finalize(statement);
    }
    if (ok) {
        ok = compact_playback_queue_locked(database->handle, total_out);
    }
    if (ok) {
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_ensure_default_playlist(struct library_db *database, int64_t *playlist_id_out) {
    if (database == NULL || database->handle == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    uint32_t existing = 0u;
    sqlite3_stmt *count_stmt = NULL;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT COUNT(*) FROM playlists WHERE is_dismissed = 0;", -1,
                           &count_stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(count_stmt) == SQLITE_ROW) {
            existing = (uint32_t)sqlite3_column_int(count_stmt, 0);
        }
        sqlite3_finalize(count_stmt);
    }
    if (existing > 0u) {
        if (playlist_id_out != NULL) {
            sqlite3_stmt *first_stmt = NULL;
            if (sqlite3_prepare_v2(database->handle,
                                   "SELECT id FROM playlists WHERE is_dismissed = 0 "
                                   "ORDER BY name_sort ASC LIMIT 1;",
                                   -1, &first_stmt, NULL) == SQLITE_OK) {
                if (sqlite3_step(first_stmt) == SQLITE_ROW) {
                    *playlist_id_out = sqlite3_column_int64(first_stmt, 0);
                }
                sqlite3_finalize(first_stmt);
            }
        }
        pthread_mutex_unlock(&database->mutex);
        return true;
    }

    const char *default_name = "DialOS Crate";
    uint64_t playlist_uid = hash_two_part_uid("playlist", default_name, "user:default");
    char name_sort[SORT_KEY_BYTES];
    build_sort_key(default_name, name_sort, sizeof(name_sort));
    sqlite3_stmt *insert_stmt = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(database->handle,
                           "INSERT INTO playlists(playlist_uid, name, name_sort, source_m3u, "
                           "is_dismissed, track_count) VALUES(?1, ?2, ?3, NULL, 0, 0) "
                           "ON CONFLICT(playlist_uid) DO UPDATE SET is_dismissed = 0;",
                           -1, &insert_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(insert_stmt, 1, (sqlite3_int64)playlist_uid);
        sqlite3_bind_text(insert_stmt, 2, default_name, -1, SQLITE_STATIC);
        sqlite3_bind_text(insert_stmt, 3, name_sort, -1, SQLITE_STATIC);
        ok = (sqlite3_step(insert_stmt) == SQLITE_DONE);
        sqlite3_finalize(insert_stmt);
    }
    if (ok && playlist_id_out != NULL) {
        sqlite3_stmt *id_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle,
                               "SELECT id FROM playlists WHERE playlist_uid = ?1;", -1, &id_stmt,
                               NULL) == SQLITE_OK) {
            sqlite3_bind_int64(id_stmt, 1, (sqlite3_int64)playlist_uid);
            if (sqlite3_step(id_stmt) == SQLITE_ROW) {
                *playlist_id_out = sqlite3_column_int64(id_stmt, 0);
            }
            sqlite3_finalize(id_stmt);
        }
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

uint32_t library_db_list_playlists_for_track(struct library_db *database, int64_t track_id,
                                             uint32_t offset, uint32_t limit,
                                             struct library_db_playlist_membership *items_out,
                                             uint32_t *total_out) {
    if (total_out != NULL) {
        *total_out = 0u;
    }
    if (database == NULL || database->handle == NULL || items_out == NULL || limit == 0u) {
        return 0u;
    }
    pthread_mutex_lock(&database->mutex);
    if (total_out != NULL) {
        sqlite3_stmt *count_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle,
                               "SELECT COUNT(*) FROM playlists WHERE is_dismissed = 0;", -1,
                               &count_stmt, NULL) == SQLITE_OK) {
            if (sqlite3_step(count_stmt) == SQLITE_ROW) {
                *total_out = (uint32_t)sqlite3_column_int(count_stmt, 0);
            }
            sqlite3_finalize(count_stmt);
        }
    }
    sqlite3_stmt *statement = NULL;
    uint32_t count = 0u;
    if (sqlite3_prepare_v2(
            database->handle,
            "SELECT p.id, p.name, p.track_count, "
            "EXISTS(SELECT 1 FROM playlist_tracks pt "
            "WHERE pt.playlist_id = p.id AND pt.track_id = ?1) "
            "FROM playlists p WHERE p.is_dismissed = 0 "
            "ORDER BY p.name_sort ASC, p.id ASC LIMIT ?2 OFFSET ?3;",
            -1, &statement, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(statement, 1, track_id);
        sqlite3_bind_int(statement, 2, (int)limit);
        sqlite3_bind_int(statement, 3, (int)offset);
        while (count < limit && sqlite3_step(statement) == SQLITE_ROW) {
            struct library_db_playlist_membership *item = &items_out[count];
            memset(item, 0, sizeof(*item));
            item->playlist_id = sqlite3_column_int64(statement, 0);
            const char *name = (const char *)sqlite3_column_text(statement, 1);
            copy_text_bounded(item->name, sizeof(item->name), name != NULL ? name : "");
            item->track_count = (uint32_t)sqlite3_column_int(statement, 2);
            item->contains_track = (sqlite3_column_int(statement, 3) != 0);
            count++;
        }
        sqlite3_finalize(statement);
    }
    pthread_mutex_unlock(&database->mutex);
    return count;
}

bool library_db_toggle_track_in_playlist(struct library_db *database, int64_t playlist_id,
                                         int64_t track_id, bool *added_out) {
    if (database == NULL || database->handle == NULL || playlist_id <= 0 || track_id <= 0) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    bool exists = false;
    sqlite3_stmt *check_stmt = NULL;
    if (sqlite3_prepare_v2(database->handle,
                           "SELECT 1 FROM playlist_tracks WHERE playlist_id = ?1 AND track_id = ?2 "
                           "LIMIT 1;",
                           -1, &check_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(check_stmt, 1, playlist_id);
        sqlite3_bind_int64(check_stmt, 2, track_id);
        exists = (sqlite3_step(check_stmt) == SQLITE_ROW);
        sqlite3_finalize(check_stmt);
    }

    bool ok = false;
    bool added = false;
    if (exists) {
        sqlite3_stmt *del_stmt = NULL;
        if (sqlite3_prepare_v2(database->handle,
                               "DELETE FROM playlist_tracks WHERE playlist_id = ?1 AND track_id = ?2;",
                               -1, &del_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(del_stmt, 1, playlist_id);
            sqlite3_bind_int64(del_stmt, 2, track_id);
            ok = (sqlite3_step(del_stmt) == SQLITE_DONE);
            sqlite3_finalize(del_stmt);
        }
    } else {
        added = true;
        sqlite3_stmt *ins_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "INSERT INTO playlist_tracks(playlist_id, position, track_id) "
                "VALUES(?1, COALESCE((SELECT MAX(position) + 1 FROM playlist_tracks "
                "WHERE playlist_id = ?1), 0), ?2);",
                -1, &ins_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(ins_stmt, 1, playlist_id);
            sqlite3_bind_int64(ins_stmt, 2, track_id);
            ok = (sqlite3_step(ins_stmt) == SQLITE_DONE);
            sqlite3_finalize(ins_stmt);
        }
    }

    if (ok) {
        sqlite3_stmt *upd_stmt = NULL;
        if (sqlite3_prepare_v2(
                database->handle,
                "UPDATE playlists SET track_count = (SELECT COUNT(*) FROM playlist_tracks "
                "WHERE playlist_id = ?1), "
                "is_customized = CASE WHEN source_m3u IS NOT NULL THEN 1 ELSE is_customized END "
                "WHERE id = ?1;",
                -1, &upd_stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(upd_stmt, 1, playlist_id);
            ok = (sqlite3_step(upd_stmt) == SQLITE_DONE);
            sqlite3_finalize(upd_stmt);
        } else {
            ok = false;
        }
    }

    if (ok) {
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);

    if (ok && added_out != NULL) {
        *added_out = added;
    }
    return ok;
}

bool library_db_save_playback_state(struct library_db *database,
                                    const struct library_db_playback_state *state) {
    if (database == NULL || database->handle == NULL || state == NULL) {
        return false;
    }
    pthread_mutex_lock(&database->mutex);
    if (!execute_sql(database->handle, "BEGIN IMMEDIATE;")) {
        pthread_mutex_unlock(&database->mutex);
        return false;
    }

    char buffer[32];
    bool ok = true;
    if (state->has_volume) {
        snprintf(buffer, sizeof(buffer), "%u", (unsigned)state->volume_level);
        ok = ok && set_meta_value(database->handle, "playback_volume", buffer);
    }
    ok = ok && set_meta_value(database->handle, "playback_shuffle",
                              state->shuffle_enabled ? "1" : "0");
    snprintf(buffer, sizeof(buffer), "%u", (unsigned)state->repeat_mode);
    ok = ok && set_meta_value(database->handle, "playback_repeat", buffer);
    ok = ok && set_meta_value(database->handle, "playback_active",
                              state->has_active_queue ? "1" : "0");
    snprintf(buffer, sizeof(buffer), "%d", (int)state->context_kind);
    ok = ok && set_meta_value(database->handle, "playback_ctx_kind", buffer);
    snprintf(buffer, sizeof(buffer), "%lld", (long long)state->context_id);
    ok = ok && set_meta_value(database->handle, "playback_ctx_id", buffer);
    ok = ok && set_meta_value(database->handle, "playback_ctx_title", state->context_title);
    snprintf(buffer, sizeof(buffer), "%u", (unsigned)state->current_slot);
    ok = ok && set_meta_value(database->handle, "playback_slot", buffer);
    snprintf(buffer, sizeof(buffer), "%lld", (long long)state->active_track_id);
    ok = ok && set_meta_value(database->handle, "playback_track_id", buffer);
    snprintf(buffer, sizeof(buffer), "%u", (unsigned)state->elapsed_ms);
    ok = ok && set_meta_value(database->handle, "playback_elapsed_ms", buffer);

    if (ok) {
        ok = execute_sql(database->handle, "COMMIT;");
    } else {
        (void)execute_sql(database->handle, "ROLLBACK;");
    }
    pthread_mutex_unlock(&database->mutex);
    return ok;
}

bool library_db_load_playback_state(struct library_db *database,
                                    struct library_db_playback_state *state_out) {
    if (database == NULL || database->handle == NULL || state_out == NULL) {
        return false;
    }
    memset(state_out, 0, sizeof(*state_out));
    pthread_mutex_lock(&database->mutex);
    char value[TRACK_METADATA_TEXT_CAPACITY];
    if (get_meta_value(database->handle, "playback_volume", value, sizeof(value))) {
        long parsed = strtol(value, NULL, 10);
        if (parsed >= 0 && parsed <= (long)VOLUME_HARD_MAX) {
            state_out->has_volume = true;
            state_out->volume_level = (uint8_t)parsed;
        }
    }
    if (get_meta_value(database->handle, "playback_shuffle", value, sizeof(value))) {
        state_out->shuffle_enabled = (strcmp(value, "1") == 0);
    }
    if (get_meta_value(database->handle, "playback_repeat", value, sizeof(value))) {
        long parsed = strtol(value, NULL, 10);
        if (parsed >= 0 && parsed <= (long)PLAYBACK_REPEAT_ONE) {
            state_out->repeat_mode = (enum playback_repeat_mode)parsed;
        }
    }
    if (get_meta_value(database->handle, "playback_active", value, sizeof(value))) {
        state_out->has_active_queue = (strcmp(value, "1") == 0);
    }
    if (get_meta_value(database->handle, "playback_ctx_kind", value, sizeof(value))) {
        state_out->context_kind = (enum library_db_collection_kind)strtol(value, NULL, 10);
    }
    if (get_meta_value(database->handle, "playback_ctx_id", value, sizeof(value))) {
        state_out->context_id = (int64_t)strtoll(value, NULL, 10);
    }
    if (get_meta_value(database->handle, "playback_ctx_title", value, sizeof(value))) {
        copy_text_bounded(state_out->context_title, sizeof(state_out->context_title), value);
    }
    if (get_meta_value(database->handle, "playback_slot", value, sizeof(value))) {
        long parsed = strtol(value, NULL, 10);
        if (parsed >= 0) {
            state_out->current_slot = (uint32_t)parsed;
        }
    }
    if (get_meta_value(database->handle, "playback_track_id", value, sizeof(value))) {
        state_out->active_track_id = (int64_t)strtoll(value, NULL, 10);
    }
    if (get_meta_value(database->handle, "playback_elapsed_ms", value, sizeof(value))) {
        unsigned long parsed = strtoul(value, NULL, 10);
        state_out->elapsed_ms = (uint32_t)parsed;
    }
    pthread_mutex_unlock(&database->mutex);
    return true;
}

#if __LINE__ > 4095
#error "library_db.c diagnostic operation IDs require a 12-bit source line"
#endif
