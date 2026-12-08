#include "test_runner.h"

#include "app.h"
#include "backlight_reader.h"
#include "crash_context.h"
#include "sqlite3.h"
#include "constants.h"
#include "render_home.h"

#include <stdio.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum call_event_kind {
    CALL_NONE = 0,
    CALL_ACQUIRE_SURFACE,
    CALL_PRESENT_SURFACE,
    CALL_SET_BRIGHTNESS,
    CALL_ENTER_SLEEP,
    CALL_BEGIN_WAKE,
    CALL_FINISH_WAKE,
    CALL_IPC_SEND,
    CALL_PROBE_HARDWARE,
    CALL_CRASH_COUNT_WRITE,
    CALL_TELEMETRY_WRITE,
    CALL_EXECUTE_SHUTDOWN
};

struct fake_platform_context {
    uint64_t now_ns;
    uint32_t pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    uint32_t *surface_pixels;
    uint32_t surface_stride_pixels;
    uint32_t present_count;
    uint64_t present_duration_ns;
    uint8_t last_brightness;
    uint8_t awake_brightness;
    struct backlight_sample backlight_sample;
    uint32_t backlight_sample_count;
    uint32_t last_backlight_sample_present_count;
    struct app_runtime *runtime;
    bool fail_home_acquire_once;
    bool fail_settled_home_acquire_once;
    bool fail_next_present;
    uint32_t failed_acquire_count;
    uint32_t failed_present_count;
    bool is_sleeping;
    bool ipc_fail_next;
    uint32_t ipc_fail_remaining;
    char ipc_messages[16][256];
    uint32_t ipc_count;
    struct hardware_status hardware;
    uint32_t crash_count_stored;
    uint32_t crash_count_writes;
    struct telemetry_snapshot last_telemetry;
    uint32_t telemetry_writes;
    bool shutdown_called;
    bool shutdown_screen_was_locked;
    struct telemetry_snapshot shutdown_telemetry;
    int32_t crash_state_mirror;
    bool has_saved_appearance;
    enum appearance_mode saved_appearance;
    uint32_t appearance_writes;
    char log_output[32768];
    size_t log_output_length;
    uint32_t log_flush_count;
    uint32_t log_sync_count;
    enum call_event_kind trace[64];
    uint32_t trace_count;
};

static void record_call(struct fake_platform_context *fake, enum call_event_kind event_kind) {
    if (fake->trace_count < 64u) {
        fake->trace[fake->trace_count++] = event_kind;
    }
}

static uint64_t fake_monotonic_ns(void *context) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    return fake->now_ns;
}

static bool fake_acquire_surface(void *context, struct framebuffer_surface *surface_out) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_ACQUIRE_SURFACE);
    if (fake->runtime != NULL && fake->runtime->state == UI_STATE_HOME &&
        fake->fail_home_acquire_once) {
        fake->fail_home_acquire_once = false;
        fake->failed_acquire_count++;
        return false;
    }
    if (fake->runtime != NULL && fake->runtime->state == UI_STATE_HOME &&
        fake->runtime->home.entry_progress >= 1.0f &&
        fake->fail_settled_home_acquire_once) {
        fake->fail_settled_home_acquire_once = false;
        fake->failed_acquire_count++;
        return false;
    }
    surface_out->pixels = fake->surface_pixels != NULL ? fake->surface_pixels : fake->pixels;
    surface_out->stride_pixels = fake->surface_pixels != NULL ? fake->surface_stride_pixels
                                                               : SCREEN_WIDTH;
    return true;
}

static bool fake_present_surface(void *context) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_PRESENT_SURFACE);
    if (fake->fail_next_present) {
        fake->fail_next_present = false;
        fake->failed_present_count++;
        return false;
    }
    fake->present_count++;
    fake->now_ns += fake->present_duration_ns;
    return true;
}

static uint8_t fake_awake_brightness(void *context) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    return fake->awake_brightness;
}

static void fake_set_brightness(void *context, uint8_t brightness) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_SET_BRIGHTNESS);
    fake->last_brightness = brightness;
}

static void fake_read_backlight(void *context, uint8_t requested_level,
                                struct backlight_sample *sample_out) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    *sample_out = fake->backlight_sample;
    sample_out->requested_level = requested_level;
    fake->backlight_sample_count++;
    fake->last_backlight_sample_present_count = fake->present_count;
}

static void fake_enter_sleep(void *context) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_ENTER_SLEEP);
    fake->last_brightness = 0u;
    fake->is_sleeping = true;
}

static void fake_begin_wake(void *context) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_BEGIN_WAKE);
    fake->is_sleeping = false;
}

static void fake_finish_wake(void *context, uint8_t restore_brightness) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_FINISH_WAKE);
    fake->last_brightness = restore_brightness;
}

static bool fake_ipc_send_player(void *context, const char *message, size_t length) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_IPC_SEND);
    if (fake->ipc_fail_remaining > 0u) {
        fake->ipc_fail_remaining--;
        return false;
    }
    if (fake->ipc_count < 16u && length < 256u) {
        memcpy(fake->ipc_messages[fake->ipc_count], message, length);
        fake->ipc_messages[fake->ipc_count][length] = '\0';
        fake->ipc_count++;
    }
    return true;
}

static void fake_probe_hardware(void *context, struct hardware_status *status_out) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_PROBE_HARDWARE);
    *status_out = fake->hardware;
}

static uint32_t fake_crash_count_read(void *context) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    return fake->crash_count_stored;
}

static void fake_crash_count_write(void *context, uint32_t count) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_CRASH_COUNT_WRITE);
    fake->crash_count_stored = count;
    fake->crash_count_writes++;
}

static void fake_telemetry_write(void *context, const struct telemetry_snapshot *snapshot) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_TELEMETRY_WRITE);
    fake->last_telemetry = *snapshot;
    fake->telemetry_writes++;
}

static void fake_execute_shutdown(void *context, bool screen_was_locked,
                                  const struct telemetry_snapshot *final_snapshot) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    record_call(fake, CALL_EXECUTE_SHUTDOWN);
    fake->shutdown_called = true;
    fake->shutdown_screen_was_locked = screen_was_locked;
    fake->shutdown_telemetry = *final_snapshot;
}

static void fake_update_crash_state_mirror(void *context, int32_t ui_state) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    fake->crash_state_mirror = ui_state;
}

static bool fake_appearance_mode_read(void *context, enum appearance_mode *mode_out) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    if (!fake->has_saved_appearance || mode_out == NULL) {
        return false;
    }
    *mode_out = fake->saved_appearance;
    return true;
}

static void fake_appearance_mode_write(void *context, enum appearance_mode mode) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    fake->has_saved_appearance = true;
    fake->saved_appearance = mode;
    fake->appearance_writes++;
}

static bool fake_log_append(void *context, const char *text, size_t length, bool sync_to_disk) {
    struct fake_platform_context *fake = (struct fake_platform_context *)context;
    fake->log_flush_count++;
    if (sync_to_disk) {
        fake->log_sync_count++;
    }
    if (fake->log_output_length + length < sizeof(fake->log_output)) {
        memcpy(fake->log_output + fake->log_output_length, text, length);
        fake->log_output_length += length;
        fake->log_output[fake->log_output_length] = '\0';
    }
    return true;
}

static void init_fake_platform(struct fake_platform_context *fake,
                               struct platform_operations *operations) {
    memset(fake, 0, sizeof(*fake));
    memset(operations, 0, sizeof(*operations));
    fake->now_ns = 1000000000ull;
    fake->hardware.battery_valid = true;
    fake->hardware.battery_percent = 85u;
    fake->hardware.sd_mounted = true;
    fake->awake_brightness = 217u;
    fake->backlight_sample.configured_level.available = true;
    fake->backlight_sample.driver_level.available = true;

    operations->context = fake;
    operations->monotonic_ns = fake_monotonic_ns;
    operations->display_acquire_surface = fake_acquire_surface;
    operations->display_present_surface = fake_present_surface;
    operations->display_awake_brightness = fake_awake_brightness;
    operations->display_set_brightness = fake_set_brightness;
    operations->display_read_backlight = fake_read_backlight;
    operations->display_enter_sleep = fake_enter_sleep;
    operations->display_begin_wake = fake_begin_wake;
    operations->display_finish_wake = fake_finish_wake;
    operations->ipc_send_player = fake_ipc_send_player;
    operations->probe_hardware_status = fake_probe_hardware;
    operations->crash_count_read = fake_crash_count_read;
    operations->crash_count_write = fake_crash_count_write;
    operations->telemetry_write = fake_telemetry_write;
    operations->execute_shutdown = fake_execute_shutdown;
    operations->update_crash_state_mirror = fake_update_crash_state_mirror;
    operations->appearance_mode_read = fake_appearance_mode_read;
    operations->appearance_mode_write = fake_appearance_mode_write;
    operations->log_append = fake_log_append;
}

static struct inbound_ipc_message make_aa24_message(uint8_t volume, uint8_t max_volume,
                                                    uint8_t brightness) {
    struct inbound_ipc_message message;
    memset(&message, 0, sizeof(message));
    message.kind = IPC_INBOUND_BOOT_CONFIG;
    message.boot_config.volume_level = volume;
    message.boot_config.max_volume = max_volume;
    message.boot_config.brightness = brightness;
    message.boot_config.has_brightness = true;
    message.boot_config.has_valid_payload = true;
    return message;
}

static volatile sig_atomic_t signal_operation_id;
static volatile sig_atomic_t signal_query_id;

static void capture_diagnostic_signal(int signal_number) {
    (void)signal_number;
    struct crash_context_marker marker = crash_context_current();
    signal_operation_id = (sig_atomic_t)crash_context_operation_id(marker);
    signal_query_id = (sig_atomic_t)crash_context_query_id(marker);
}

static void *capture_thread_diagnostic_context(void *argument) {
    struct crash_context_marker *captured_marker = (struct crash_context_marker *)argument;
    struct crash_context_marker previous_marker = crash_context_enter(91u, 92u);
    *captured_marker = crash_context_current();
    crash_context_restore(previous_marker);
    return NULL;
}

static int capture_diagnostic_context_during_sqlite(void *context) {
    bool *signal_raised = (bool *)context;
    if (!*signal_raised) {
        *signal_raised = true;
        (void)raise(SIGUSR1);
    }
    return 0;
}

static void test_crash_context_lifecycle(void) {
    struct crash_context_marker unknown_marker = crash_context_current();
    TEST_ASSERT_EQ_U32(0u, crash_context_operation_id(unknown_marker));
    TEST_ASSERT_EQ_U32(0u, crash_context_query_id(unknown_marker));

    struct crash_context_marker initial_marker = crash_context_enter(12u, 34u);
    struct crash_context_marker active_marker = crash_context_current();
    TEST_ASSERT_EQ_U32(12u, crash_context_operation_id(active_marker));
    TEST_ASSERT_EQ_U32(34u, crash_context_query_id(active_marker));
    struct sigaction signal_action;
    memset(&signal_action, 0, sizeof(signal_action));
    signal_action.sa_handler = capture_diagnostic_signal;
    sigemptyset(&signal_action.sa_mask);
    (void)sigaction(SIGUSR1, &signal_action, NULL);
    signal_operation_id = 0;
    signal_query_id = 0;
    (void)raise(SIGUSR1);
    TEST_ASSERT_EQ_U32(12u, (uint32_t)signal_operation_id);
    TEST_ASSERT_EQ_U32(34u, (uint32_t)signal_query_id);

    struct crash_context_marker nested_marker = crash_context_enter(56u, 78u);
    crash_context_restore(nested_marker);
    active_marker = crash_context_current();
    TEST_ASSERT_EQ_U32(12u, crash_context_operation_id(active_marker));
    TEST_ASSERT_EQ_U32(34u, crash_context_query_id(active_marker));

    struct crash_context_marker worker_marker = {0};
    pthread_t worker_thread;
    TEST_ASSERT_EQ_I32(0, pthread_create(&worker_thread, NULL,
                                         capture_thread_diagnostic_context,
                                         &worker_marker));
    TEST_ASSERT_EQ_I32(0, pthread_join(worker_thread, NULL));
    TEST_ASSERT_EQ_U32(91u, crash_context_operation_id(worker_marker));
    TEST_ASSERT_EQ_U32(92u, crash_context_query_id(worker_marker));
    active_marker = crash_context_current();
    TEST_ASSERT_EQ_U32(12u, crash_context_operation_id(active_marker));
    TEST_ASSERT_EQ_U32(34u, crash_context_query_id(active_marker));

    crash_context_restore(initial_marker);
    unknown_marker = crash_context_current();
    TEST_ASSERT_EQ_U32(0u, crash_context_operation_id(unknown_marker));
    TEST_ASSERT_EQ_U32(0u, crash_context_query_id(unknown_marker));
}

static void test_sqlite_crash_context_during_step(void) {
    char temp_template[] = "/tmp/dialos_sqlite_context_XXXXXX";
    char *temp_directory = mkdtemp(temp_template);
    TEST_ASSERT_TRUE(temp_directory != NULL);
    struct library_db database;
    TEST_ASSERT_TRUE(library_db_open(&database, temp_directory));

    struct sigaction signal_action;
    memset(&signal_action, 0, sizeof(signal_action));
    signal_action.sa_handler = capture_diagnostic_signal;
    sigemptyset(&signal_action.sa_mask);
    (void)sigaction(SIGUSR1, &signal_action, NULL);
    signal_operation_id = 0;
    signal_query_id = 0;
    bool signal_raised = false;
    sqlite3_progress_handler(database.handle, 1, capture_diagnostic_context_during_sqlite,
                             &signal_raised);
    struct library_db_counts counts;
    memset(&counts, 0, sizeof(counts));
    TEST_ASSERT_TRUE(library_db_read_counts(&database, &counts));
    sqlite3_progress_handler(database.handle, 0, NULL, NULL);
    TEST_ASSERT_TRUE(signal_raised);
    TEST_ASSERT_TRUE(signal_operation_id > 0);
    TEST_ASSERT_TRUE(signal_query_id > 0);
    TEST_ASSERT_TRUE(signal_operation_id < 4096);
    TEST_ASSERT_TRUE((uint32_t)signal_query_id <= CRASH_QUERY_ID_MASK);
    printf("  SQLITE signal_context operation_id=%d query_id=%d\n",
           (int)signal_operation_id, (int)signal_query_id);
    struct crash_context_marker completed_marker = crash_context_current();
    TEST_ASSERT_EQ_U32(0u, crash_context_operation_id(completed_marker));
    TEST_ASSERT_EQ_U32(0u, crash_context_query_id(completed_marker));
    char database_path[320];
    snprintf(database_path, sizeof(database_path), "%s/library.db", temp_directory);
    library_db_close(&database);
    unlink(database_path);
    rmdir(temp_directory);
}

static void test_crash_formatting_and_count_parsing(void) {
    struct crash_record record = {.signal_number = 11, .fault_address = 0x0u,
                                  .program_counter = 0x00401234ull,
                                  .return_address = 0x00401000ull, .uptime_ms = 4210ull,
                                  .ui_state = 0, .crash_count = 2u,
                                  .operation_id = 37u, .query_id = 913u, .thread_id = 28u};
    char buffer[CRASH_LOG_BUFFER_BYTES];
    size_t written = crash_format_record(&record, buffer, sizeof(buffer));

    TEST_ASSERT_TRUE(written > 0u);
    TEST_ASSERT_EQ_STR(
        "signal=11\nsi_addr=0x00000000\npc=0x00401234\nra=0x00401000\n"
        "uptime_ms=4210\nui_state=0\ncrash_count=2\noperation_id=37\nquery_id=913\n"
        "thread_id=28\n",
        buffer);

    /* Truncation check */
    char tiny_buffer[16];
    size_t truncated = crash_format_record(&record, tiny_buffer, sizeof(tiny_buffer));
    TEST_ASSERT_EQ_U32(15u, (uint32_t)truncated);
    TEST_ASSERT_EQ_U32('\0', (uint32_t)tiny_buffer[15]);

    /* Count parsing */
    TEST_ASSERT_EQ_U32(0u, crash_parse_count("", 0u));
    TEST_ASSERT_EQ_U32(0u, crash_parse_count("0\n", 2u));
    TEST_ASSERT_EQ_U32(3u, crash_parse_count("3\r\n", 3u));
    TEST_ASSERT_EQ_U32(0u, crash_parse_count("abc", 3u));
    TEST_ASSERT_EQ_U32(UINT32_MAX, crash_parse_count("99999999999999", 14u));

    /* Threshold check */
    TEST_ASSERT_FALSE(crash_should_enter_screen(0u));
    TEST_ASSERT_FALSE(crash_should_enter_screen(2u));
    TEST_ASSERT_TRUE(crash_should_enter_screen(3u));
    TEST_ASSERT_TRUE(crash_should_enter_screen(5u));
}

static void test_crash_atomic_files_and_readonly_fallback(void) {
    char temp_template[] = "/tmp/dialos_test_XXXXXX";
    char *temp_directory = mkdtemp(temp_template);
    TEST_ASSERT_TRUE(temp_directory != NULL);

    char count_path[256];
    char count_temp[256];
    char log_dir[256];
    char log_temp[256];
    char log_final[256];
    snprintf(count_path, sizeof(count_path), "%s/crash_count", temp_directory);
    snprintf(count_temp, sizeof(count_temp), "%s/.crash_count.tmp", temp_directory);
    snprintf(log_dir, sizeof(log_dir), "%s/.dial-os", temp_directory);
    snprintf(log_temp, sizeof(log_temp), "%s/.dial-os/.crash.log.tmp", temp_directory);
    snprintf(log_final, sizeof(log_final), "%s/.dial-os/crash.log", temp_directory);

    TEST_ASSERT_EQ_U32(1u, crash_increment_count_file(count_path, count_temp));
    TEST_ASSERT_EQ_U32(2u, crash_increment_count_file(count_path, count_temp));
    TEST_ASSERT_EQ_U32(3u, crash_increment_count_file(count_path, count_temp));

    struct crash_record record = {.signal_number = 11, .fault_address = 0x10ull,
                                  .program_counter = 0x20ull, .return_address = 0x30ull,
                                  .uptime_ms = 500ull, .ui_state = 2, .crash_count = 3u};
    /* Unmounted SD skips cleanly */
    TEST_ASSERT_FALSE(crash_write_log_atomic(&record, false, log_dir, log_temp, log_final));
    /* Mounted SD writes atomically */
    TEST_ASSERT_TRUE(crash_write_log_atomic(&record, true, log_dir, log_temp, log_final));

    FILE *log_file = fopen(log_final, "r");
    TEST_ASSERT_TRUE(log_file != NULL);
    char contents[256];
    size_t read_bytes = fread(contents, 1u, sizeof(contents) - 1u, log_file);
    contents[read_bytes] = '\0';
    fclose(log_file);
    TEST_ASSERT_TRUE(strstr(contents, "crash_count=3\n") != NULL);

    /* Read-only directory triggers graceful failure without crashing */
    TEST_ASSERT_EQ_I32(0, chmod(log_dir, 0555));
    TEST_ASSERT_FALSE(crash_write_log_atomic(&record, true, log_dir, log_temp, log_final));
    chmod(log_dir, 0755);

    unlink(log_final);
    rmdir(log_dir);
    unlink(count_path);
    rmdir(temp_directory);
}

static void test_crash_log_line_formatting_and_append(void) {
    struct crash_record record = {.signal_number = 11, .fault_address = 0x10ull,
                                  .program_counter = 0x20ull, .return_address = 0x30ull,
                                  .uptime_ms = 500ull, .ui_state = 2, .crash_count = 3u};

    char line_buffer[CRASH_LOG_BUFFER_BYTES];
    size_t line_length = crash_format_log_line(&record, line_buffer, sizeof(line_buffer));
    TEST_ASSERT_TRUE(line_length > 0u);
    TEST_ASSERT_EQ_STR(
        "[500ms] CRASH signal=11 si_addr=0x00000010 pc=0x00000020 ra=0x00000030 "
        "ui_state=2 crash_count=3 operation_id=0 query_id=0 thread_id=0\n",
        line_buffer);
    TEST_ASSERT_EQ_U32(0u, (uint32_t)crash_format_log_line(NULL, line_buffer, sizeof(line_buffer)));
    TEST_ASSERT_EQ_U32(0u, (uint32_t)crash_format_log_line(&record, NULL, sizeof(line_buffer)));
    TEST_ASSERT_EQ_U32(0u, (uint32_t)crash_format_log_line(&record, line_buffer, 0u));

    char temp_template[] = "/tmp/dialos_crash_append_XXXXXX";
    char *temp_directory = mkdtemp(temp_template);
    TEST_ASSERT_TRUE(temp_directory != NULL);

    char log_dir[256];
    char log_path[256];
    snprintf(log_dir, sizeof(log_dir), "%s/.dial-os", temp_directory);
    snprintf(log_path, sizeof(log_path), "%s/.dial-os/dialos.log", temp_directory);

    TEST_ASSERT_FALSE(crash_append_log_line(&record, false, log_dir, log_path));
    TEST_ASSERT_FALSE(crash_append_log_line(NULL, true, log_dir, log_path));
    TEST_ASSERT_FALSE(crash_append_log_line(&record, true, log_dir, NULL));

    TEST_ASSERT_EQ_I32(0, mkdir(log_dir, 0755));
    FILE *seed_file = fopen(log_path, "w");
    TEST_ASSERT_TRUE(seed_file != NULL);
    fputs("[0ms] BOOT start appearance=dark crash_count=0\n", seed_file);
    fclose(seed_file);

    TEST_ASSERT_TRUE(crash_append_log_line(&record, true, log_dir, log_path));

    FILE *read_file = fopen(log_path, "r");
    TEST_ASSERT_TRUE(read_file != NULL);
    char contents[512];
    size_t read_bytes = fread(contents, 1u, sizeof(contents) - 1u, read_file);
    contents[read_bytes] = '\0';
    fclose(read_file);

    TEST_ASSERT_TRUE(strstr(contents, "[0ms] BOOT start appearance=dark crash_count=0\n") != NULL);
    TEST_ASSERT_TRUE(
        strstr(contents,
               "[500ms] CRASH signal=11 si_addr=0x00000010 pc=0x00000020 ra=0x00000030 "
               "ui_state=2 crash_count=3 operation_id=0 query_id=0 thread_id=0\n") != NULL);

    unlink(log_path);
    rmdir(log_dir);
    rmdir(temp_directory);
}

static void advance_runtime_ticks(struct app_runtime *runtime, struct fake_platform_context *fake,
                                  uint64_t duration_ms) {
    uint64_t end_ns = fake->now_ns + duration_ms * NANOSECONDS_PER_MILLISECOND;
    while (fake->now_ns < end_ns) {
        fake->now_ns += BOOT_FRAME_PERIOD_NS;
        if (fake->now_ns > end_ns) {
            fake->now_ns = end_ns;
        }
        app_handle_tick(runtime, fake->now_ns);
    }
}

static void test_platform_awake_target_ignores_stock_aa24_value(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    fake.awake_brightness = 34u;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    fake.runtime = &runtime;
    TEST_ASSERT_EQ_U32(34u, runtime.requested_brightness);
    TEST_ASSERT_EQ_U32(34u, fake.last_brightness);

    struct inbound_ipc_message aa24 = make_aa24_message(30u, 100u, 255u);
    app_handle_ipc_message(&runtime, &aa24);
    TEST_ASSERT_EQ_U32(34u, runtime.requested_brightness);
    TEST_ASSERT_EQ_U32(34u, fake.last_brightness);
    TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "stock_setting=255") != NULL);
    app_destroy(&runtime);
}

static void test_brightness_correction_retries_after_locked_report_and_wake(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    fake.runtime = &runtime;
    struct inbound_ipc_message matching_aa24 = make_aa24_message(30u, 100u, 217u);
    app_handle_ipc_message(&runtime, &matching_aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);

    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_LOCKED, runtime.state);
    uint32_t command_count_before_report = fake.ipc_count;
    struct inbound_ipc_message mismatched_aa24 = make_aa24_message(30u, 100u, 55u);
    app_handle_ipc_message(&runtime, &mismatched_aa24);
    TEST_ASSERT_EQ_U32(command_count_before_report, fake.ipc_count);
    advance_runtime_ticks(&runtime, &fake, IPC_RETRY_INTERVAL_MS * 2u);
    TEST_ASSERT_EQ_U32(command_count_before_report, fake.ipc_count);

    fake.ipc_fail_remaining = 1u;
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);
    TEST_ASSERT_EQ_U32(command_count_before_report, fake.ipc_count);
    advance_runtime_ticks(&runtime, &fake, IPC_RETRY_INTERVAL_MS - 1u);
    TEST_ASSERT_EQ_U32(command_count_before_report, fake.ipc_count);
    advance_runtime_ticks(&runtime, &fake, 1u);
    TEST_ASSERT_EQ_U32(command_count_before_report + 1u, fake.ipc_count);
    TEST_ASSERT_EQ_STR("0654000C00D9", fake.ipc_messages[fake.ipc_count - 1u]);

    app_handle_ipc_message(&runtime, &matching_aa24);
    TEST_ASSERT_EQ_U32(command_count_before_report + 1u, fake.ipc_count);
    app_destroy(&runtime);
}

static void test_nominal_boot_aa24_retry_and_a607(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    fake.runtime = &runtime;

    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);
    TEST_ASSERT_EQ_U32(1u, fake.present_count);
    TEST_ASSERT_EQ_U32(217u, fake.last_brightness);
    TEST_ASSERT_EQ_U32(1u, runtime.animation_frames);

    /* Early tick does not draw extra frames */
    fake.now_ns += 5000000ull;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_U32(1u, runtime.animation_frames);

    /* Paced frame advances once deadline passes */
    fake.now_ns += BOOT_FRAME_PERIOD_NS;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_U32(2u, runtime.animation_frames);

    /* aa24 is recorded but the application target stays fixed while boot continues. */
    fake.ipc_fail_remaining = 1u;
    fake.now_ns += 100000000ull;
    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 22u);
    app_handle_ipc_message(&runtime, &aa24);

    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);
    TEST_ASSERT_EQ_U32(217u, fake.last_brightness);
    TEST_ASSERT_FALSE(runtime.idle_poweroff_disabled);
    TEST_ASSERT_TRUE(runtime.pending_disable_idle_poweroff);
    TEST_ASSERT_EQ_U32(0u, fake.telemetry_writes);

    /* Retry at +500 ms succeeds while still in boot animation */
    advance_runtime_ticks(&runtime, &fake, IPC_RETRY_INTERVAL_MS);
    TEST_ASSERT_TRUE(runtime.idle_poweroff_disabled);
    TEST_ASSERT_FALSE(runtime.pending_disable_idle_poweroff);
    TEST_ASSERT_EQ_U32(3u, fake.ipc_count);
    TEST_ASSERT_EQ_STR("0664000C0000", fake.ipc_messages[0]);
    TEST_ASSERT_EQ_STR("0711000C0078", fake.ipc_messages[1]);
    TEST_ASSERT_EQ_STR("0654000C00D9", fake.ipc_messages[2]);

    /* The first Home acquire may fail; retry until the first frame is actually presented. */
    fake.fail_home_acquire_once = true;
    uint32_t boot_frame_attempts = 0u;
    while (runtime.state != UI_STATE_READY && boot_frame_attempts < 700u) {
        fake.now_ns += BOOT_FRAME_PERIOD_NS;
        app_handle_tick(&runtime, fake.now_ns);
        boot_frame_attempts++;
    }
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);
    TEST_ASSERT_EQ_U32(1u, fake.failed_acquire_count);
    TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "home_first_presented") == NULL);
    advance_runtime_ticks(&runtime, &fake, 17u);
    TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "home_first_presented") != NULL);
    TEST_ASSERT_EQ_U32(fake.present_count, fake.last_backlight_sample_present_count);
    TEST_ASSERT_EQ_U32(0u, fake.telemetry_writes);

    /* A failed acquire at settled entry must not emit the settled marker until its retry. */
    fake.fail_settled_home_acquire_once = true;
    uint32_t failed_acquire_count = fake.failed_acquire_count;
    uint32_t frame_attempts = 0u;
    while (fake.failed_acquire_count == failed_acquire_count && frame_attempts < 100u) {
        fake.now_ns += BOOT_FRAME_PERIOD_NS;
        app_handle_tick(&runtime, fake.now_ns);
        frame_attempts++;
    }
    TEST_ASSERT_EQ_U32(failed_acquire_count + 1u, fake.failed_acquire_count);
    TEST_ASSERT_FALSE(runtime.home_entry_logged);
    TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "home_settled") == NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "home_settled") == NULL);
    advance_runtime_ticks(&runtime, &fake, 17u);
    TEST_ASSERT_TRUE(runtime.home_entry_logged);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "home_settled") != NULL);
    TEST_ASSERT_EQ_U32(fake.present_count, fake.last_backlight_sample_present_count);

    /* Continue after the successful settled retry; telemetry flushes after transition settles. */
    advance_runtime_ticks(&runtime, &fake, 850u);
    TEST_ASSERT_EQ_U32(1u, fake.telemetry_writes);
    TEST_ASSERT_TRUE(fake.last_telemetry.idle_poweroff_disabled);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "BACKLIGHT") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output,
                            "aa24_received requested=217 restore_target=217 configured_available=1 "
                            "configured=0 driver_available=1 driver=0 stock_available=1 stock_setting=22") !=
                     NULL);

    /* a607 triggers one-time re-send of 0664000C0000 */
    struct inbound_ipc_message a607 = {0};
    a607.kind = IPC_INBOUND_INPUT_MODE_READY;
    app_handle_ipc_message(&runtime, &a607);
    TEST_ASSERT_EQ_U32(4u, fake.ipc_count);
    TEST_ASSERT_EQ_STR("0664000C0000", fake.ipc_messages[3]);
    struct inbound_ipc_message matching_aa24 = make_aa24_message(48u, 85u, 217u);
    app_handle_ipc_message(&runtime, &matching_aa24);
    TEST_ASSERT_EQ_U32(4u, fake.ipc_count);

    /* Second a607 does not spam 0664 or brightness correction */
    app_handle_ipc_message(&runtime, &a607);
    TEST_ASSERT_EQ_U32(4u, fake.ipc_count);
    app_destroy(&runtime);
}

static void test_warning_timeout_and_late_recovery(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);

    /* Just before 12000 ms stays in BOOT_ANIMATION */
    advance_runtime_ticks(&runtime, &fake, AA24_WARNING_TIMEOUT_MS - 100u);
    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);

    /* At 12000 ms enters WARNING with finite poll timeout for 60 fps animation */
    fake.now_ns = runtime.startup_ns + AA24_WARNING_TIMEOUT_MS * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_I32(UI_STATE_WARNING, runtime.state);
    int32_t warning_poll_ms = app_compute_poll_timeout_ms(&runtime, fake.now_ns);
    TEST_ASSERT_TRUE(warning_poll_ms > 0 && warning_poll_ms <= 17);

    /* Late aa24 recovers into BOOT_ANIMATION (Act 02) and finishes into READY */
    fake.now_ns += 3000ull * NANOSECONDS_PER_MILLISECOND;
    struct inbound_ipc_message aa24 = make_aa24_message(30u, 100u, 150u);
    app_handle_ipc_message(&runtime, &aa24);
    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);
    TEST_ASSERT_TRUE(runtime.idle_poweroff_disabled);

    advance_runtime_ticks(&runtime, &fake, 2200u);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);
    app_destroy(&runtime);
}

static void test_aa22_delayed_sd_probes_and_stability_reset(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    fake.crash_count_stored = 2u;
    fake.hardware.sd_mounted = false;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);

    struct inbound_ipc_message aa24 = make_aa24_message(20u, 80u, 100u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);
    uint32_t presents_at_ready = fake.present_count;

    /* aa22 triggers immediate probe plus +500 ms and +1500 ms follow-ups */
    struct inbound_ipc_message aa22 = {0};
    aa22.kind = IPC_INBOUND_SDCARD_EVENT;
    aa22.sdcard_inserted = true;
    app_handle_ipc_message(&runtime, &aa22);
    TEST_ASSERT_EQ_U32(presents_at_ready, fake.present_count);

    /* Simulate mount completing just before +500 ms probe */
    fake.hardware.sd_mounted = true;
    fake.now_ns += SD_MOUNT_FOLLOWUP_FIRST_MS * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_TRUE(runtime.hardware.sd_mounted);
    TEST_ASSERT_TRUE(runtime.home.telemetry.sd_mounted);
    TEST_ASSERT_FALSE(runtime.sd_followup_first_pending);

    /* +1500 ms probe clears second pending follow-up */
    fake.now_ns += 1000ull * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_FALSE(runtime.sd_followup_second_pending);

    /* Stability reset at 9999 ms has not reset yet; at 10000 ms resets to 0 */
    fake.now_ns = runtime.ready_entered_ns + (READY_STABILITY_WINDOW_MS - 1u) * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_U32(0u, fake.crash_count_writes);

    fake.now_ns = runtime.ready_entered_ns + READY_STABILITY_WINDOW_MS * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_U32(1u, fake.crash_count_writes);
    TEST_ASSERT_EQ_U32(0u, fake.crash_count_stored);
    app_destroy(&runtime);
}

static void test_volume_lock_wake_ordering_and_shutdown(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    fake.runtime = &runtime;

    struct inbound_ipc_message aa24 = make_aa24_message(0u, 2u, 140u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);

    /* aa24 forces max_volume=120; Vol- clamps at 0 and Vol+ steps by 1 */
    TEST_ASSERT_EQ_U32(MAX_VOLUME_DEFAULT, runtime.max_volume);
    app_handle_button_action(&runtime, BUTTON_ACTION_VOLUME_DOWN);
    TEST_ASSERT_EQ_U32(0u, runtime.volume_level);
    app_handle_button_action(&runtime, BUTTON_ACTION_VOLUME_UP);
    app_handle_button_action(&runtime, BUTTON_ACTION_VOLUME_UP);
    app_handle_button_action(&runtime, BUTTON_ACTION_VOLUME_UP);
    TEST_ASSERT_EQ_U32(3u, runtime.volume_level);

    /* Locked pocket controls: Vol- adjusts global volume without waking LCD */
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_LOCKED, runtime.state);
    TEST_ASSERT_TRUE(fake.is_sleeping);
    app_handle_button_action(&runtime, BUTTON_ACTION_VOLUME_DOWN);
    TEST_ASSERT_EQ_U32(2u, runtime.volume_level);
    TEST_ASSERT_TRUE(fake.is_sleeping);
    TEST_ASSERT_EQ_STR("0715000C0002", fake.ipc_messages[fake.ipc_count - 1u]);
    fake.backlight_sample.configured_level.available = false;
    fake.backlight_sample.driver_level.available = false;
    struct inbound_ipc_message locked_aa24 = make_aa24_message(2u, 2u, 77u);
    app_handle_ipc_message(&runtime, &locked_aa24);
    TEST_ASSERT_EQ_U32(0u, runtime.requested_brightness);
    TEST_ASSERT_EQ_U32(0u, fake.last_brightness);

    fake.trace_count = 0u;
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);
    TEST_ASSERT_EQ_U32(6u, fake.trace_count);
    TEST_ASSERT_EQ_I32(CALL_BEGIN_WAKE, fake.trace[0]);
    TEST_ASSERT_EQ_I32(CALL_PROBE_HARDWARE, fake.trace[1]);
    TEST_ASSERT_EQ_I32(CALL_ACQUIRE_SURFACE, fake.trace[2]);
    TEST_ASSERT_EQ_I32(CALL_PRESENT_SURFACE, fake.trace[3]);
    TEST_ASSERT_EQ_I32(CALL_FINISH_WAKE, fake.trace[4]);
    TEST_ASSERT_EQ_I32(CALL_IPC_SEND, fake.trace[5]);
    TEST_ASSERT_EQ_STR("0654000C00D9", fake.ipc_messages[fake.ipc_count - 1u]);
    TEST_ASSERT_EQ_U32(217u, fake.last_brightness);
    TEST_ASSERT_EQ_U32(217u, runtime.requested_brightness);
    TEST_ASSERT_EQ_U32(0u, fake.failed_present_count);
    TEST_ASSERT_TRUE(fake.backlight_sample_count >= 7u);
    advance_runtime_ticks(&runtime, &fake, 17u);
    TEST_ASSERT_EQ_U32(fake.present_count, fake.last_backlight_sample_present_count);

    /* The locked report cannot replace the awake restore target. */
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_LOCKED, runtime.state);
    const char *locked_update_log = strstr(
        fake.log_output, "aa24_locked_ignored requested=0 restore_target=217 "
                         "configured_available=0 configured=0");
    const char *sleep_log = strstr(fake.log_output,
                                   "after_sleep requested=0 restore_target=217");
    const char *wake_log = strstr(fake.log_output, "before_lcd_wake requested=0");
    const char *first_home_frame_log = strstr(fake.log_output,
                                               "wake_home_presented requested=0");
    const char *restore_log = strstr(fake.log_output,
                                       "after_brightness_restore requested=217");
    const char *settled_home_log = strstr(fake.log_output,
                                         "wake_home_settled_after_restore requested=217");
    TEST_ASSERT_TRUE(locked_update_log != NULL && sleep_log != NULL && wake_log != NULL &&
                     first_home_frame_log != NULL && restore_log != NULL &&
                     settled_home_log != NULL);
    TEST_ASSERT_TRUE(sleep_log < locked_update_log && locked_update_log < wake_log &&
                     wake_log < first_home_frame_log && first_home_frame_log < restore_log &&
                     restore_log < settled_home_log);

    uint32_t settled_trace_sample_count = fake.backlight_sample_count;
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    advance_runtime_ticks(&runtime, &fake, 17u);
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_LOCKED, runtime.state);
    TEST_ASSERT_EQ_U32(settled_trace_sample_count, fake.backlight_sample_count);

    uint32_t presents_before_shutdown = fake.present_count;
    fake.now_ns += 5000ull * NANOSECONDS_PER_MILLISECOND;
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_LONG);
    TEST_ASSERT_TRUE(app_is_shutting_down(&runtime));
    TEST_ASSERT_TRUE(fake.shutdown_called);
    TEST_ASSERT_TRUE(fake.shutdown_screen_was_locked);
    TEST_ASSERT_EQ_U32(presents_before_shutdown, fake.present_count);
    TEST_ASSERT_EQ_STR("0715000C0000", fake.ipc_messages[fake.ipc_count - 1u]);
    app_destroy(&runtime);
}

static void test_failed_wake_presentation_retries_trace_marker(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    fake.runtime = &runtime;

    struct inbound_ipc_message aa24 = make_aa24_message(48u, 120u, 91u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);

    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_LOCKED, runtime.state);
    fake.fail_next_present = true;
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_READY, runtime.state);
    TEST_ASSERT_EQ_U32(1u, fake.failed_present_count);
    TEST_ASSERT_EQ_U32(217u, fake.last_brightness);
    TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "wake_home_presented") == NULL);

    fake.fail_settled_home_acquire_once = true;
    advance_runtime_ticks(&runtime, &fake, 17u);
    TEST_ASSERT_EQ_U32(1u, fake.failed_acquire_count);
    TEST_ASSERT_FALSE(runtime.backlight_trace_finished);
    TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "wake_home_settled_after_restore") == NULL);

    advance_runtime_ticks(&runtime, &fake, 17u);
    TEST_ASSERT_TRUE(runtime.backlight_trace_finished);
    TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "wake_home_presented") != NULL);
    const char *restore_log = strstr(runtime.logger.buffer, "after_brightness_restore requested=217");
    const char *presentation_log = strstr(runtime.logger.buffer, "wake_home_presented requested=217");
    const char *settled_log = strstr(runtime.logger.buffer,
                                     "wake_home_settled_after_restore requested=217");
    TEST_ASSERT_TRUE(restore_log != NULL && presentation_log != NULL && settled_log != NULL);
    TEST_ASSERT_TRUE(restore_log < presentation_log && presentation_log < settled_log);
    TEST_ASSERT_EQ_U32(fake.present_count, fake.last_backlight_sample_present_count);
    app_destroy(&runtime);
}

static void test_crash_screen_gate_and_ipc_ignoring(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    fake.crash_count_stored = CRASH_LOOP_THRESHOLD;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);

    TEST_ASSERT_EQ_I32(UI_STATE_CRASH_SCREEN, runtime.state);
    TEST_ASSERT_EQ_I32(-1, app_compute_poll_timeout_ms(&runtime, fake.now_ns));
    TEST_ASSERT_EQ_U32(1u, fake.ipc_count);
    TEST_ASSERT_EQ_STR("0664000C0000", fake.ipc_messages[0]);

    /* Inbound aa24 is ignored in CRASH_SCREEN */
    struct inbound_ipc_message aa24 = make_aa24_message(30u, 100u, 150u);
    app_handle_ipc_message(&runtime, &aa24);
    TEST_ASSERT_EQ_I32(UI_STATE_CRASH_SCREEN, runtime.state);

    /* Power long-press draws shutdown frame and shuts down */
    uint32_t presents_before = fake.present_count;
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_LONG);
    TEST_ASSERT_TRUE(fake.shutdown_called);
    TEST_ASSERT_FALSE(fake.shutdown_screen_was_locked);
    TEST_ASSERT_EQ_U32(presents_before + 1u, fake.present_count);
    app_destroy(&runtime);
}

static void test_home_touch_appearance_persistence_and_live_telemetry(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    fake.has_saved_appearance = true;
    fake.saved_appearance = APPEARANCE_MODE_LIGHT;
    fake.hardware.sd_free_valid = true;
    fake.hardware.sd_free_megabytes = 43622ull;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    TEST_ASSERT_EQ_I32(APPEARANCE_MODE_LIGHT, runtime.appearance_mode);

    /* Finish boot into UI_STATE_HOME */
    struct inbound_ipc_message aa24 = make_aa24_message(60u, 102u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    TEST_ASSERT_EQ_U32(50u, runtime.home.telemetry.volume_percent);
    TEST_ASSERT_EQ_U32(100u, runtime.home.telemetry.volume_limit_percent);

    /* Advance 60 FPS frames on Home */
    uint32_t presents_before = fake.present_count;
    advance_runtime_ticks(&runtime, &fake, 850u);
    TEST_ASSERT_TRUE(fake.present_count > presents_before + 40u);
    TEST_ASSERT_TRUE(runtime.home_frames > 40u);

    /* Live IPC playback, elapsed, volume, and stop updates */
    const char *play_json =
        "{\"song\":\"{\\\"song_name\\\":\\\"Test Track\\\",\\\"song_duration_time\\\":180000}\",\"state\":0}";
    char play_frame[256];
    size_t play_total = 8u + strlen(play_json);
    snprintf(play_frame, sizeof(play_frame), "a202%04X%s", (unsigned)play_total, play_json);
    struct inbound_ipc_message play_msg;
    TEST_ASSERT_TRUE(protocol_parse_inbound_ipc(play_frame, play_total, &play_msg));
    app_handle_ipc_message(&runtime, &play_msg);
    TEST_ASSERT_EQ_I32(HOME_PLAYBACK_PLAYING, runtime.home.telemetry.playback_mode);
    TEST_ASSERT_EQ_STR("Test Track", runtime.home.telemetry.track_title);
    TEST_ASSERT_EQ_U32(180000u, runtime.home.telemetry.duration_ms);

    struct inbound_ipc_message elapsed_msg;
    TEST_ASSERT_TRUE(protocol_parse_inbound_ipc("a103001000004A38", 16u, &elapsed_msg));
    app_handle_ipc_message(&runtime, &elapsed_msg);
    TEST_ASSERT_EQ_U32(19000u, runtime.home.telemetry.elapsed_ms);

    struct inbound_ipc_message vol_msg;
    TEST_ASSERT_TRUE(protocol_parse_inbound_ipc("a714000C0078", 12u, &vol_msg));
    app_handle_ipc_message(&runtime, &vol_msg);
    TEST_ASSERT_EQ_U32(120u, runtime.volume_level);
    TEST_ASSERT_EQ_U32(100u, runtime.home.telemetry.volume_percent);

    /* Drag to Settings (slot 3), tap to open inline preview, tap row 0 to toggle Light -> Dark */
    struct touch_event drag_down = {TOUCH_EVENT_DOWN, 120, 150, 10000ull};
    struct touch_event drag_move = {TOUCH_EVENT_MOVE, 232, 150, 10026ull};
    struct touch_event drag_up = {TOUCH_EVENT_UP, 232, 150, 10052ull};
    app_handle_touch_event(&runtime, &drag_down);
    app_handle_touch_event(&runtime, &drag_move);
    app_handle_touch_event(&runtime, &drag_up);
    advance_runtime_ticks(&runtime, &fake, 600u);
    TEST_ASSERT_EQ_I32(HOME_APP_SETTINGS, home_wrap_app_slot(runtime.home.focused_slot));

    struct touch_event tap_hero_down = {TOUCH_EVENT_DOWN, 180, 148, 10700ull};
    struct touch_event tap_hero_up = {TOUCH_EVENT_UP, 180, 148, 10730ull};
    app_handle_touch_event(&runtime, &tap_hero_down);
    app_handle_touch_event(&runtime, &tap_hero_up);
    advance_runtime_ticks(&runtime, &fake, 650u);

    struct touch_event row0_down = {TOUCH_EVENT_DOWN, 180, 182, 11400ull};
    struct touch_event row0_up = {TOUCH_EVENT_UP, 180, 182, 11430ull};
    app_handle_touch_event(&runtime, &row0_down);
    app_handle_touch_event(&runtime, &row0_up);
    TEST_ASSERT_EQ_I32(APPEARANCE_MODE_DARK, runtime.appearance_mode);
    TEST_ASSERT_EQ_I32(APPEARANCE_MODE_DARK, fake.saved_appearance);
    TEST_ASSERT_EQ_U32(1u, fake.appearance_writes);

    /* Power long-press logs Home FPS telemetry */
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_LONG);
    TEST_ASSERT_TRUE(fake.shutdown_called);
    TEST_ASSERT_TRUE(fake.shutdown_telemetry.home_frames > 0u);
    TEST_ASSERT_TRUE(fake.shutdown_telemetry.home_fps_x10 > 0u);
    app_destroy(&runtime);
}

static void test_warning_tap_to_retry_recovery(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    advance_runtime_ticks(&runtime, &fake, AA24_WARNING_TIMEOUT_MS + 50u);
    TEST_ASSERT_EQ_I32(UI_STATE_WARNING, runtime.state);

    /* Tap outside button (on HOLD POWER TO SHUT DOWN caption at Y=310) does not retry */
    struct touch_event caption_down = {TOUCH_EVENT_DOWN, 180, 310, 12900ull};
    struct touch_event caption_up = {TOUCH_EVENT_UP, 180, 310, 12930ull};
    app_handle_touch_event(&runtime, &caption_down);
    TEST_ASSERT_FALSE(runtime.boot.warning_retry_pressed);
    app_handle_touch_event(&runtime, &caption_up);
    TEST_ASSERT_EQ_I32(UI_STATE_WARNING, runtime.state);

    /* Touch down on TAP TO RETRY button (180, 268) triggers instant press inversion */
    uint32_t presents_before_down = fake.present_count;
    struct touch_event drag_down = {TOUCH_EVENT_DOWN, 180, 268, 12950ull};
    app_handle_touch_event(&runtime, &drag_down);
    TEST_ASSERT_TRUE(runtime.boot.warning_retry_pressed);
    TEST_ASSERT_TRUE(fake.present_count > presents_before_down);

    /* Dragging outside button clears press inversion and does not retry on release */
    uint32_t presents_before_move = fake.present_count;
    struct touch_event drag_move = {TOUCH_EVENT_MOVE, 180, 200, 12970ull};
    struct touch_event drag_up = {TOUCH_EVENT_UP, 180, 200, 12990ull};
    app_handle_touch_event(&runtime, &drag_move);
    TEST_ASSERT_FALSE(runtime.boot.warning_retry_pressed);
    TEST_ASSERT_TRUE(fake.present_count > presents_before_move);
    app_handle_touch_event(&runtime, &drag_up);
    TEST_ASSERT_EQ_I32(UI_STATE_WARNING, runtime.state);

    /* Clean tap on TAP TO RETRY button (180, 268) -> (182, 266) returns to BOOT_PHASE_BUFFER */
    struct touch_event retry_down = {TOUCH_EVENT_DOWN, 180, 268, 13000ull};
    struct touch_event retry_up = {TOUCH_EVENT_UP, 182, 266, 13030ull};
    app_handle_touch_event(&runtime, &retry_down);
    TEST_ASSERT_TRUE(runtime.boot.warning_retry_pressed);
    app_handle_touch_event(&runtime, &retry_up);
    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);
    TEST_ASSERT_EQ_I32(BOOT_PHASE_BUFFER, runtime.boot.phase);
    TEST_ASSERT_FALSE(runtime.boot.warning_retry_pressed);
    TEST_ASSERT_TRUE(runtime.boot.retry_ripple_active);
    app_destroy(&runtime);
}

static void test_boot_large_stall_delta_does_not_skip_signal_lock_and_handoff(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);

    /* aa1d/aa1e/aa1f during boot must NOT trigger synchronous hardware probes */
    uint32_t probes_before_events = 0u;
    for (uint32_t index = 0u; index < fake.trace_count; index++) {
        if (fake.trace[index] == CALL_PROBE_HARDWARE) {
            probes_before_events++;
        }
    }
    struct inbound_ipc_message bat_msg = {0};
    bat_msg.kind = IPC_INBOUND_BATTERY_EVENT;
    app_handle_ipc_message(&runtime, &bat_msg);
    struct inbound_ipc_message usb_msg = {0};
    usb_msg.kind = IPC_INBOUND_USB_CABLE_EVENT;
    usb_msg.usb_connected = true;
    app_handle_ipc_message(&runtime, &usb_msg);

    uint32_t probes_after_events = 0u;
    for (uint32_t index = 0u; index < fake.trace_count; index++) {
        if (fake.trace[index] == CALL_PROBE_HARDWARE) {
            probes_after_events++;
        }
    }
    TEST_ASSERT_EQ_U32(probes_before_events, probes_after_events);

    /* Send aa24 and advance to just before Signal Lock (~3.35s) */
    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 3350u);
    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);

    /* Inject a 3000 ms OS stall: clamped boot delta must NOT skip Acts 03 & 04 into Home */
    fake.now_ns += 3000ull * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_I32(UI_STATE_BOOT_ANIMATION, runtime.state);
    TEST_ASSERT_TRUE(runtime.boot.phase != BOOT_PHASE_COMPLETED);
    app_destroy(&runtime);
}

static void test_persistent_event_and_performance_logging(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);

    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);

    /* Complete Home entry (0.78s) + 5.0s performance heartbeat window */
    advance_runtime_ticks(&runtime, &fake, 5900u);
    TEST_ASSERT_TRUE(fake.log_flush_count > 0u);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "=== SESSION START ===") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "BOOT start") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "IPC rx aa24") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "BOOT complete -> home") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "HOME entry_complete") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "PERF home") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "keyboard_frames=0") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "tick_max_ms=") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "cov_ram=") != NULL);

    /* Power lock and shutdown flush with sync_to_disk = true */
    uint32_t syncs_before_lock = fake.log_sync_count;
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_TRUE(fake.log_sync_count > syncs_before_lock);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "POWER lock") != NULL);

    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_LONG);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "POWER shutdown") != NULL);
    app_destroy(&runtime);
}

static void wait_for_library_scan_ready(struct app_runtime *runtime,
                                        struct fake_platform_context *fake) {
    for (uint32_t spin = 0u;
         spin < 500u && runtime->library_scan_started && !runtime->library_scan_finished_handled;
         spin++) {
        usleep(1000u);
        advance_runtime_ticks(runtime, fake, 20u);
    }
    TEST_ASSERT_TRUE(runtime->library_scan_finished_handled);
}

static pthread_t boot_test_thread;
static atomic_bool hold_database_open;
static atomic_bool database_open_entered;
static struct library_db_scanner *boot_test_scanner;

static int hold_boot_database(sqlite3 *database, char **error_message,
                              const sqlite3_api_routines *extensions) {
    (void)database;
    (void)error_message;
    (void)extensions;
    atomic_store(&database_open_entered, true);
    if (!pthread_equal(pthread_self(), boot_test_thread)) {
        while (atomic_load(&hold_database_open) &&
               !atomic_load(&boot_test_scanner->cancel_requested)) {
            usleep(1000u);
        }
    }
    return SQLITE_OK;
}

static void exercise_pending_catalog(bool remove_card) {
    char directory[] = "/tmp/dialos-boot-open-XXXXXX";
    TEST_ASSERT_TRUE(mkdtemp(directory) != NULL);
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    operations.library_dialos_directory = directory;
    operations.library_music_root = directory;
    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    advance_runtime_ticks(&runtime, &fake, 900u);
    boot_test_thread = pthread_self();
    boot_test_scanner = &runtime.library_scanner;
    atomic_store(&hold_database_open, true);
    atomic_store(&database_open_entered, false);
    TEST_ASSERT_EQ_I32(SQLITE_OK, sqlite3_auto_extension((void (*)(void))hold_boot_database));
    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    for (unsigned attempt = 0; attempt < 1000u && !atomic_load(&database_open_entered); attempt++) {
        usleep(1000u);
    }
    uint32_t starting_frames = fake.present_count;
    advance_runtime_ticks(&runtime, &fake, 100u);
    bool pending = !runtime.library_db_open_ok && !runtime.library_scan_finished_handled;
    if (remove_card) {
        fake.hardware.sd_mounted = false;
        struct inbound_ipc_message removal = {.kind = IPC_INBOUND_SDCARD_EVENT};
        app_handle_ipc_message(&runtime, &removal);
    }
    atomic_store(&hold_database_open, false);
    sqlite3_cancel_auto_extension((void (*)(void))hold_boot_database);
    TEST_ASSERT_TRUE(atomic_load(&database_open_entered));
    TEST_ASSERT_TRUE(pending);
    TEST_ASSERT_TRUE(fake.present_count >= starting_frames + 5u);
    if (remove_card) {
        TEST_ASSERT_FALSE(runtime.library_scan_started);
        TEST_ASSERT_FALSE(runtime.library_scanner.worker_running);
        TEST_ASSERT_TRUE(runtime.library_db.handle == NULL);
    } else {
        wait_for_library_scan_ready(&runtime, &fake);
        TEST_ASSERT_TRUE(runtime.library_db_open_ok);
        TEST_ASSERT_EQ_U32(0u, runtime.home.telemetry.track_count);
        TEST_ASSERT_TRUE(strstr(runtime.logger.buffer, "max_present_gap_us=") != NULL);
    }
    app_destroy(&runtime);
    char database_path[256];
    snprintf(database_path, sizeof(database_path), "%s/library.db", directory);
    unlink(database_path);
    rmdir(directory);
}

static void test_boot_presents_frames_during_database_open(void) {
    exercise_pending_catalog(false);
}

static void test_card_removal_during_database_open(void) {
    exercise_pending_catalog(true);
}

static void test_failed_boot_catalog_open_reaches_home(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    operations.library_dialos_directory = "/dev/null/dialos";
    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10000u);
    TEST_ASSERT_FALSE(runtime.library_db_open_ok);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "catalog opened=0") != NULL);
    app_destroy(&runtime);
}

static void test_library_boot_scan_playback_and_sd_hotswap(void) {
    char base_directory[256];
    char music_directory[300];
    char dialos_directory[300];
    char temp_directory[300];
    snprintf(base_directory, sizeof(base_directory), "/tmp/dialos_app_lib_%d", (int)getpid());
    char remove_command[320];
    snprintf(remove_command, sizeof(remove_command), "rm -rf \"%s\"", base_directory);
    (void)system(remove_command);
    mkdir(base_directory, 0755);
    snprintf(music_directory, sizeof(music_directory), "%s/sdcard", base_directory);
    snprintf(dialos_directory, sizeof(dialos_directory), "%s/sdcard/.dial-os", base_directory);
    snprintf(temp_directory, sizeof(temp_directory), "%s/tmp", base_directory);
    mkdir(music_directory, 0755);
    mkdir(dialos_directory, 0755);
    mkdir(temp_directory, 0755);

    /* Create a minimal WAV file inside music_directory/Artist/Album/ */
    char artist_directory[340], album_directory[380], wav_path[420];
    snprintf(artist_directory, sizeof(artist_directory), "%s/Test Artist", music_directory);
    snprintf(album_directory, sizeof(album_directory), "%s/Test Album", artist_directory);
    snprintf(wav_path, sizeof(wav_path), "%s/01 - Test Song.wav", album_directory);
    mkdir(artist_directory, 0755);
    mkdir(album_directory, 0755);
    FILE *wav_file = fopen(wav_path, "wb");
    TEST_ASSERT_TRUE(wav_file != NULL);
    uint8_t wav_header[44] = {'R','I','F','F',36,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
                              0x44,0xAC,0,0,0x88,0x58,1,0,2,0,16,0,'d','a','t','a',0,0,0,0};
    fwrite(wav_header, 1u, 44u, wav_file);
    fclose(wav_file);

    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_directory;
    operations.library_dialos_directory = dialos_directory;
    operations.library_temp_directory = temp_directory;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10000u);

    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    TEST_ASSERT_EQ_U32(1u, runtime.home.telemetry.track_count);
    TEST_ASSERT_EQ_U32(1u, runtime.home.telemetry.album_count);

    /* Enter Library via Home carousel (drag to Library slot 1, tap center) */
    struct touch_event drag_down = {TOUCH_EVENT_DOWN, 240, 150, 11000ull};
    struct touch_event drag_move = {TOUCH_EVENT_MOVE, 128, 150, 11030ull};
    struct touch_event drag_up = {TOUCH_EVENT_UP, 128, 150, 11060ull};
    app_handle_touch_event(&runtime, &drag_down);
    app_handle_touch_event(&runtime, &drag_move);
    app_handle_touch_event(&runtime, &drag_up);
    advance_runtime_ticks(&runtime, &fake, 600u);

    struct touch_event tap_down = {TOUCH_EVENT_DOWN, 180, 148, 12000ull};
    struct touch_event tap_up = {TOUCH_EVENT_UP, 180, 148, 12030ull};
    app_handle_touch_event(&runtime, &tap_down);
    app_handle_touch_event(&runtime, &tap_up);
    advance_runtime_ticks(&runtime, &fake, 700u);
    TEST_ASSERT_EQ_I32(ACTIVE_SCREEN_LIBRARY_SHELL, runtime.home.active_screen);

    /* Tap All Songs tile (index 5 -> scroll down 2 or tap after scrolling) */
    runtime.library.view_stack[0].scroll_position = 2.0f;
    runtime.library.view_stack[0].target_index = 2;
    struct touch_event all_songs_down = {TOUCH_EVENT_DOWN, 244, 152, 13000ull};
    struct touch_event all_songs_up = {TOUCH_EVENT_UP, 244, 152, 13030ull};
    app_handle_touch_event(&runtime, &all_songs_down);
    app_handle_touch_event(&runtime, &all_songs_up);
    advance_runtime_ticks(&runtime, &fake, 350u);
    TEST_ASSERT_EQ_I32(LIB_VIEW_TRACKS, library_controller_current_view(&runtime.library)->kind);

    /* Tap track 0 -> sends 0100 M3U IPC and enters Now Playing */
    uint32_t ipc_before = fake.ipc_count;
    struct touch_event track_down = {TOUCH_EVENT_DOWN, 180, 126, 14000ull};
    struct touch_event track_up = {TOUCH_EVENT_UP, 180, 126, 14030ull};
    app_handle_touch_event(&runtime, &track_down);
    app_handle_touch_event(&runtime, &track_up);
    TEST_ASSERT_EQ_I32(ACTIVE_SCREEN_NOW_PLAYING_SHELL, runtime.home.active_screen);
    TEST_ASSERT_TRUE(fake.ipc_count > ipc_before);
    bool found_play_m3u = false;
    for (uint32_t idx = ipc_before; idx < fake.ipc_count; idx++) {
        if (strncmp(fake.ipc_messages[idx], "0100", 4u) == 0) {
            found_play_m3u = true;
        }
    }
    TEST_ASSERT_TRUE(found_play_m3u);

    /* Left-edge back-swipe returns from Now Playing to Library */
    struct touch_event back_down = {TOUCH_EVENT_DOWN, 6, 180, 14100ull};
    struct touch_event back_move = {TOUCH_EVENT_MOVE, 180, 180, 14130ull};
    struct touch_event back_up = {TOUCH_EVENT_UP, 180, 180, 14150ull};
    app_handle_touch_event(&runtime, &back_down);
    app_handle_touch_event(&runtime, &back_move);
    app_handle_touch_event(&runtime, &back_up);
    advance_runtime_ticks(&runtime, &fake, 400u);
    TEST_ASSERT_EQ_I32(ACTIVE_SCREEN_LIBRARY_SHELL, runtime.home.active_screen);

    /* Tap same active track -> sends 0201 toggle */
    ipc_before = fake.ipc_count;
    app_handle_touch_event(&runtime, &track_down);
    app_handle_touch_event(&runtime, &track_up);
    TEST_ASSERT_EQ_U32(ipc_before + 1u, fake.ipc_count);
    TEST_ASSERT_EQ_STR("0201000C0000", fake.ipc_messages[fake.ipc_count - 1u]);

    /* SD hot-unplug (aa22 inserted=0) clears catalog & zeros counts */
    fake.hardware.sd_mounted = false;
    struct inbound_ipc_message sdcard_removed = {0};
    sdcard_removed.kind = IPC_INBOUND_SDCARD_EVENT;
    sdcard_removed.sdcard_inserted = false;
    app_handle_ipc_message(&runtime, &sdcard_removed);
    TEST_ASSERT_EQ_U32(0u, runtime.home.telemetry.track_count);
    TEST_ASSERT_FALSE(runtime.library_db_open_ok);

    app_destroy(&runtime);
    (void)system(remove_command);
}

static void write_minimal_2x2_png(const char *path) {
    /* Valid 2x2 RGBA/RGB stored-deflate PNG (67 bytes) */
    static const uint8_t PNG_2X2[79] = {
        0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
        0x00u, 0x00u, 0x00u, 0x0Du, 0x49u, 0x48u, 0x44u, 0x52u,
        0x00u, 0x00u, 0x00u, 0x02u, 0x00u, 0x00u, 0x00u, 0x02u,
        0x08u, 0x02u, 0x00u, 0x00u, 0x00u, 0xFDu, 0xD4u, 0x9Au, 0x73u,
        0x00u, 0x00u, 0x00u, 0x19u, 0x49u, 0x44u, 0x41u, 0x54u,
        0x78u, 0x01u, 0x01u, 0x0Eu, 0x00u, 0xF1u, 0xFFu,
        0x00u, 0xFFu, 0x00u, 0x00u, 0xFFu, 0x00u, 0x00u,
        0x00u, 0xFFu, 0x00u, 0x00u, 0xFFu, 0x00u, 0x00u,
        0x23u, 0xC8u, 0x05u, 0xF9u, 0x6Du, 0x62u, 0x7Du, 0xD4u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x49u, 0x45u, 0x4Eu, 0x44u,
    };
    /* Note: append IEND CRC32 (0xAE 0x42 0x60 0x82) */
    static const uint8_t IEND_CRC[4] = {0xAEu, 0x42u, 0x60u, 0x82u};
    FILE *file = fopen(path, "wb");
    if (file != NULL) {
        fwrite(PNG_2X2, 1u, sizeof(PNG_2X2), file);
        fwrite(IEND_CRC, 1u, sizeof(IEND_CRC), file);
        fclose(file);
    }
}

static void test_boot_cover_precache_defers_past_wake_and_recovers_sd_flicker(void) {
    char base_directory[256];
    char music_directory[300];
    char dialos_directory[300];
    char temp_directory[300];
    snprintf(base_directory, sizeof(base_directory), "/tmp/dialos_app_pre_%d", (int)getpid());
    char remove_command[320];
    snprintf(remove_command, sizeof(remove_command), "rm -rf \"%s\"", base_directory);
    (void)system(remove_command);
    mkdir(base_directory, 0755);
    snprintf(music_directory, sizeof(music_directory), "%s/sdcard", base_directory);
    snprintf(dialos_directory, sizeof(dialos_directory), "%s/sdcard/.dial-os", base_directory);
    snprintf(temp_directory, sizeof(temp_directory), "%s/tmp", base_directory);
    mkdir(music_directory, 0755);
    mkdir(dialos_directory, 0755);
    mkdir(temp_directory, 0755);

    char artist_directory[340], album_directory[380], wav_path[420], cover_path[420];
    snprintf(artist_directory, sizeof(artist_directory), "%s/Test Artist", music_directory);
    snprintf(album_directory, sizeof(album_directory), "%s/Test Album", artist_directory);
    snprintf(wav_path, sizeof(wav_path), "%s/01 - Test Song.wav", album_directory);
    snprintf(cover_path, sizeof(cover_path), "%s/cover.png", album_directory);
    mkdir(artist_directory, 0755);
    mkdir(album_directory, 0755);
    FILE *wav_file = fopen(wav_path, "wb");
    TEST_ASSERT_TRUE(wav_file != NULL);
    uint8_t wav_header[44] = {'R','I','F','F',36,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
                              0x44,0xAC,0,0,0x88,0x58,1,0,2,0,16,0,'d','a','t','a',0,0,0,0};
    fwrite(wav_header, 1u, 44u, wav_file);
    fclose(wav_file);
    write_minimal_2x2_png(cover_path);

    /* Case 1: Act 01 must NOT precache; transient SD false at aa24 recovers within 500 ms */
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_directory;
    operations.library_dialos_directory = dialos_directory;
    operations.library_temp_directory = temp_directory;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);

    /* Advance 800 ms (still in Act 01 WAKE): neither scan nor precache must have started */
    advance_runtime_ticks(&runtime, &fake, 800u);
    TEST_ASSERT_EQ_I32(BOOT_PHASE_WAKE, runtime.boot.phase);
    TEST_ASSERT_FALSE(runtime.library_scan_started);
    TEST_ASSERT_FALSE(runtime.boot_cover_precache_started);
    TEST_ASSERT_EQ_U32(0u, runtime.library_covers.precache_decoded);

    /* Enter Act 02 and deliver aa24 while SD momentarily reports unmounted (remount race) */
    advance_runtime_ticks(&runtime, &fake, 200u);
    TEST_ASSERT_EQ_I32(BOOT_PHASE_BUFFER, runtime.boot.phase);
    fake.hardware.sd_mounted = false;
    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    TEST_ASSERT_FALSE(runtime.library_scan_started);

    /* Step 600 ms while unmounted, then restore SD mount -> 500 ms probe recovers and scans */
    advance_runtime_ticks(&runtime, &fake, 600u);
    fake.hardware.sd_mounted = true;
    advance_runtime_ticks(&runtime, &fake, 1000u);
    wait_for_library_scan_ready(&runtime, &fake);
    TEST_ASSERT_EQ_U32(1u, runtime.home.telemetry.album_count);
    for (uint32_t spin = 0u;
         spin < 500u && library_cover_cache_is_boot_precaching(&runtime.library_covers); spin++) {
        usleep(1000u);
        advance_runtime_ticks(&runtime, &fake, 20u);
    }
    advance_runtime_ticks(&runtime, &fake, 8000u);

    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    TEST_ASSERT_EQ_U32(1u, runtime.library_covers.precache_decoded);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "BOOT precache_start") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "BOOT precache_done") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "BOOT sd_recovered") != NULL);
    struct library_db_collection albums_col = {LIBRARY_DB_COLLECTION_ALBUMS, 0};
    struct library_db_row album_row;
    TEST_ASSERT_EQ_U32(1u, library_db_fetch_window(&runtime.library_db, &albums_col,
                                                   LIBRARY_SORT_ALPHABETICAL, 0u, 1u, &album_row));
    TEST_ASSERT_TRUE(library_cover_cache_lookup_or_load_disk(&runtime.library_covers,
                                                             album_row.uid) != NULL);
    app_destroy(&runtime);

    /* Case 2: If SD stays unmounted > 2.5 s after aa24, boot finishes without deadlocking */
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_directory;
    operations.library_dialos_directory = dialos_directory;
    operations.library_temp_directory = temp_directory;
    fake.hardware.sd_mounted = false;
    app_initialize(&runtime, &operations);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 10000u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    app_destroy(&runtime);

    (void)system(remove_command);
}

static void test_warm_boot_delta_check_runs_in_boot_and_preserves_home_counts(void) {
    char base_directory[256];
    char music_directory[300];
    char dialos_directory[300];
    char temp_directory[300];
    snprintf(base_directory, sizeof(base_directory), "/tmp/dialos_app_delta_%d", (int)getpid());
    char remove_command[320];
    snprintf(remove_command, sizeof(remove_command), "rm -rf \"%s\"", base_directory);
    (void)system(remove_command);
    mkdir(base_directory, 0755);
    snprintf(music_directory, sizeof(music_directory), "%s/sdcard", base_directory);
    snprintf(dialos_directory, sizeof(dialos_directory), "%s/sdcard/.dial-os", base_directory);
    snprintf(temp_directory, sizeof(temp_directory), "%s/tmp", base_directory);
    mkdir(music_directory, 0755);
    mkdir(dialos_directory, 0755);
    mkdir(temp_directory, 0755);

    char artist_directory[340], album_directory[380], wav_one[420], wav_two[420];
    snprintf(artist_directory, sizeof(artist_directory), "%s/Test Artist", music_directory);
    snprintf(album_directory, sizeof(album_directory), "%s/Test Album", artist_directory);
    snprintf(wav_one, sizeof(wav_one), "%s/01 - First.wav", album_directory);
    snprintf(wav_two, sizeof(wav_two), "%s/02 - Second.wav", album_directory);
    mkdir(artist_directory, 0755);
    mkdir(album_directory, 0755);
    uint8_t wav_header[44] = {'R','I','F','F',36,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
                              0x44,0xAC,0,0,0x88,0x58,1,0,2,0,16,0,'d','a','t','a',0,0,0,0};
    FILE *file_one = fopen(wav_one, "wb");
    TEST_ASSERT_TRUE(file_one != NULL);
    fwrite(wav_header, 1u, 44u, file_one);
    fclose(file_one);

    /* Boot 1 (cold): builds library.idx */
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_directory;
    operations.library_dialos_directory = dialos_directory;
    operations.library_temp_directory = temp_directory;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    struct inbound_ipc_message aa24 = make_aa24_message(48u, 85u, 180u);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10000u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    TEST_ASSERT_EQ_U32(1u, runtime.home.telemetry.track_count);
    app_destroy(&runtime);

    /* Boot 2 (warm, unchanged SD): incremental sync runs during boot, Home stays idle & populated */
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_directory;
    operations.library_dialos_directory = dialos_directory;
    operations.library_temp_directory = temp_directory;
    app_initialize(&runtime, &operations);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10900u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    TEST_ASSERT_EQ_U32(1u, runtime.home.telemetry.track_count);
    TEST_ASSERT_EQ_U32(1u, runtime.home.telemetry.album_count);
    TEST_ASSERT_TRUE(runtime.library_scan_finished_handled);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "added=0 updated=0 moved=0 removed=0") != NULL);
    app_destroy(&runtime);

    /* Boot 3 (warm, 2nd track added): incremental sync adds 1 track during boot, Home opens with 2 */
    FILE *file_two = fopen(wav_two, "wb");
    TEST_ASSERT_TRUE(file_two != NULL);
    fwrite(wav_header, 1u, 44u, file_two);
    fclose(file_two);
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_directory;
    operations.library_dialos_directory = dialos_directory;
    operations.library_temp_directory = temp_directory;
    app_initialize(&runtime, &operations);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10900u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);
    TEST_ASSERT_EQ_U32(2u, runtime.home.telemetry.track_count);
    TEST_ASSERT_EQ_U32(1u, runtime.home.telemetry.album_count);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "added=1 updated=0 moved=0 removed=0") != NULL);
    app_destroy(&runtime);

    (void)system(remove_command);
}

static void create_two_track_test_sd(char *root_out, size_t root_cap, char *music_out,
                                     size_t music_cap, char *dialos_out, size_t dialos_cap,
                                     char *temp_out, size_t temp_cap) {
    char template_path[] = "/tmp/dialos_app_np_XXXXXX";
    char *temp_root = mkdtemp(template_path);
    TEST_ASSERT_TRUE(temp_root != NULL);
    snprintf(root_out, root_cap, "%s", temp_root);
    snprintf(music_out, music_cap, "%s/music", temp_root);
    snprintf(dialos_out, dialos_cap, "%s/.dial-os", temp_root);
    snprintf(temp_out, temp_cap, "%s/tmp", temp_root);
    TEST_ASSERT_EQ_I32(0, mkdir(music_out, 0755));
    TEST_ASSERT_EQ_I32(0, mkdir(temp_out, 0755));

    char wav_one[320];
    char wav_two[320];
    snprintf(wav_one, sizeof(wav_one), "%s/01_alpha.wav", music_out);
    snprintf(wav_two, sizeof(wav_two), "%s/02_beta.wav", music_out);
    static const uint8_t WAV_HEADER[44] = {
        'R', 'I', 'F', 'F', 36, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
        16,  0,   0,   0,   1,  0, 2, 0, 68,  172, 0,   0,   16,  177, 2,   0,
        4,   0,   16,  0,   'd', 'a', 't', 'a', 0, 0, 0, 0};
    FILE *file_one = fopen(wav_one, "wb");
    TEST_ASSERT_TRUE(file_one != NULL);
    fwrite(WAV_HEADER, 1u, 44u, file_one);
    fclose(file_one);
    FILE *file_two = fopen(wav_two, "wb");
    TEST_ASSERT_TRUE(file_two != NULL);
    fwrite(WAV_HEADER, 1u, 44u, file_two);
    fclose(file_two);
}

static void test_now_playing_global_buttons_locked_and_volume_hud(void) {
    char root_dir[256], music_dir[288], dialos_dir[288], temp_dir[288];
    create_two_track_test_sd(root_dir, sizeof(root_dir), music_dir, sizeof(music_dir), dialos_dir,
                             sizeof(dialos_dir), temp_dir, sizeof(temp_dir));
    char remove_command[320];
    snprintf(remove_command, sizeof(remove_command), "rm -rf '%s'", root_dir);

    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_dir;
    operations.library_dialos_directory = dialos_dir;
    operations.library_temp_directory = temp_dir;
    fake.hardware.sd_mounted = true;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    struct inbound_ipc_message aa24 = make_aa24_message(40u, 85u, 100u);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10900u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);

    /* Launch playback directly via Library All Songs -> enters Now Playing */
    struct library_db_collection all_songs = {LIBRARY_DB_COLLECTION_TRACKS_ALL, 0};
    struct library_db_row first_row;
    TEST_ASSERT_EQ_U32(1u, library_db_fetch_window(&runtime.library_db, &all_songs,
                                                   LIBRARY_SORT_ALPHABETICAL, 0u, 1u, &first_row));
    struct playback_engine_effects effects;
    TEST_ASSERT_TRUE(playback_engine_launch_context(&runtime.playback, &all_songs, "All Songs",
                                                    first_row.id, false, false, &effects));
    runtime.playback.slice_count = 2u;
    now_playing_controller_enter(&runtime.now_playing, NP_RETURN_HOME, NP_OPEN_FROM_HOME, true,
                                 0.0f, runtime.volume_level);
    runtime.home.active_screen = ACTIVE_SCREEN_NOW_PLAYING_SHELL;
    runtime.now_playing_entered_from_home = true;

    /* Volume up on Now Playing activates Volume HUD & updates global volume */
    app_handle_button_action(&runtime, BUTTON_ACTION_VOLUME_UP);
    TEST_ASSERT_EQ_U32(41u, runtime.volume_level);
    TEST_ASSERT_TRUE(runtime.now_playing.volume_hud_active);
    TEST_ASSERT_EQ_U32(home_normalize_volume_percent(41u), runtime.home.telemetry.volume_percent);

    /* Exit back to Home -> Vol+ updates global volume silently WITHOUT Volume HUD */
    runtime.now_playing.volume_hud_active = false;
    runtime.home.active_screen = ACTIVE_SCREEN_HOME;
    runtime.now_playing_entered_from_home = false;
    app_handle_button_action(&runtime, BUTTON_ACTION_VOLUME_UP);
    TEST_ASSERT_EQ_U32(42u, runtime.volume_level);
    TEST_ASSERT_FALSE(runtime.now_playing.volume_hud_active);
    TEST_ASSERT_EQ_U32(home_normalize_volume_percent(42u), runtime.home.telemetry.volume_percent);

    /* Global Play/Pause & Next/Prev work on Home and while UI_STATE_LOCKED without waking */
    uint32_t ipc_before = fake.ipc_count;
    app_handle_button_action(&runtime, BUTTON_ACTION_PLAY_PAUSE);
    TEST_ASSERT_FALSE(runtime.playback.is_playing);
    TEST_ASSERT_EQ_STR("0201000C0000", fake.ipc_messages[fake.ipc_count - 1u]);

    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_LOCKED, runtime.state);
    TEST_ASSERT_TRUE(fake.is_sleeping);

    ipc_before = fake.ipc_count;
    app_handle_button_action(&runtime, BUTTON_ACTION_PLAY_PAUSE);
    TEST_ASSERT_TRUE(runtime.playback.is_playing);
    TEST_ASSERT_TRUE(fake.is_sleeping);
    TEST_ASSERT_EQ_U32(ipc_before + 1u, fake.ipc_count);

    app_handle_button_action(&runtime, BUTTON_ACTION_NEXT_TRACK);
    TEST_ASSERT_EQ_U32(1u, runtime.playback.current_slot);
    TEST_ASSERT_TRUE(fake.is_sleeping);

    /* 3-second rule on Prev while elapsed >= 3000ms restarts current track */
    runtime.playback.elapsed_ms = 5200u;
    app_handle_button_action(&runtime, BUTTON_ACTION_PREV_TRACK);
    TEST_ASSERT_EQ_U32(1u, runtime.playback.current_slot);
    TEST_ASSERT_TRUE(strncmp(fake.ipc_messages[fake.ipc_count - 1u], "0103", 4u) == 0);
    TEST_ASSERT_TRUE(fake.is_sleeping);

    app_destroy(&runtime);
    (void)system(remove_command);
}

static void test_now_playing_persistence_across_reboot_and_resume_seek(void) {
    char root_dir[256], music_dir[288], dialos_dir[288], temp_dir[288];
    create_two_track_test_sd(root_dir, sizeof(root_dir), music_dir, sizeof(music_dir), dialos_dir,
                             sizeof(dialos_dir), temp_dir, sizeof(temp_dir));
    char remove_command[320];
    snprintf(remove_command, sizeof(remove_command), "rm -rf '%s'", root_dir);

    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_dir;
    operations.library_dialos_directory = dialos_dir;
    operations.library_temp_directory = temp_dir;
    fake.hardware.sd_mounted = true;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    struct inbound_ipc_message aa24 = make_aa24_message(50u, 85u, 100u);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10900u);

    struct library_db_collection all_songs = {LIBRARY_DB_COLLECTION_TRACKS_ALL, 0};
    struct library_db_row first_row;
    TEST_ASSERT_EQ_U32(1u, library_db_fetch_window(&runtime.library_db, &all_songs,
                                                   LIBRARY_SORT_ALPHABETICAL, 0u, 1u, &first_row));
    struct playback_engine_effects effects;
    TEST_ASSERT_TRUE(playback_engine_launch_context(&runtime.playback, &all_songs, "All Songs",
                                                    first_row.id, false, false, &effects));
    runtime.playback.slice_count = 2u;
    TEST_ASSERT_TRUE(playback_engine_toggle_shuffle(&runtime.playback, &effects));
    TEST_ASSERT_TRUE(playback_engine_cycle_repeat(&runtime.playback, &effects));
    TEST_ASSERT_EQ_I32(PLAYBACK_REPEAT_ALL, runtime.playback.repeat_mode);

    runtime.volume_level = 77u;
    runtime.playback.elapsed_ms = 42000u;
    runtime.persistence_dirty = true;

    /* Shutdown saves volume 77 (before sending mute 0715000C0000) */
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_LONG);
    TEST_ASSERT_TRUE(fake.shutdown_called);
    app_destroy(&runtime);

    /* Reboot fresh runtime against same DB */
    init_fake_platform(&fake, &operations);
    operations.library_music_root = music_dir;
    operations.library_dialos_directory = dialos_dir;
    operations.library_temp_directory = temp_dir;
    fake.hardware.sd_mounted = true;
    app_initialize(&runtime, &operations);
    app_handle_ipc_message(&runtime, &aa24);
    wait_for_library_scan_ready(&runtime, &fake);
    advance_runtime_ticks(&runtime, &fake, 10900u);

    TEST_ASSERT_EQ_U32(77u, runtime.volume_level);
    TEST_ASSERT_TRUE(runtime.playback.shuffle_enabled);
    TEST_ASSERT_EQ_I32(PLAYBACK_REPEAT_ALL, runtime.playback.repeat_mode);
    TEST_ASSERT_TRUE(runtime.playback.has_active_track);
    TEST_ASSERT_FALSE(runtime.playback.is_playing);
    TEST_ASSERT_EQ_U32(42000u, runtime.playback.elapsed_ms);
    TEST_ASSERT_TRUE(runtime.library.has_active_track);
    TEST_ASSERT_TRUE(runtime.library.active_album_uid != 0ull);

    bool restored_vol_ipc = false;
    for (uint32_t idx = 0u; idx < fake.ipc_count; idx++) {
        if (strcmp(fake.ipc_messages[idx], "0715000C004D") == 0) {
            restored_vol_ipc = true;
        }
    }
    TEST_ASSERT_TRUE(restored_vol_ipc);

    /* Pressing Play launches slice and sends deferred 0103 seek once a202 confirms playing */
    uint32_t ipc_before = fake.ipc_count;
    app_handle_button_action(&runtime, BUTTON_ACTION_PLAY_PAUSE);
    TEST_ASSERT_TRUE(fake.ipc_count > ipc_before);
    TEST_ASSERT_TRUE(strncmp(fake.ipc_messages[fake.ipc_count - 1u], "0100", 4u) == 0);

    struct inbound_ipc_message playing_msg = {0};
    playing_msg.kind = IPC_INBOUND_PLAYBACK_STATUS;
    playing_msg.playback_status.has_state = true;
    playing_msg.playback_status.state = IPC_PLAYBACK_PLAYING;
    playing_msg.playback_status.has_track_path = true;
    snprintf(playing_msg.playback_status.track_path,
             sizeof(playing_msg.playback_status.track_path), "%s",
             runtime.playback.active_track.path);
    ipc_before = fake.ipc_count;
    app_handle_ipc_message(&runtime, &playing_msg);
    TEST_ASSERT_TRUE(fake.ipc_count > ipc_before);
    TEST_ASSERT_TRUE(strncmp(fake.ipc_messages[fake.ipc_count - 1u], "0103", 4u) == 0);

    app_destroy(&runtime);
    (void)system(remove_command);
}

static void test_now_playing_bezel_volume_swipe_updates_runtime_and_ipc(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    runtime.state = UI_STATE_HOME;
    runtime.home.active_screen = ACTIVE_SCREEN_NOW_PLAYING_SHELL;
    runtime.playback.has_active_track = true;
    runtime.volume_level = 30u;
    runtime.max_volume = 120u;
    now_playing_controller_enter(&runtime.now_playing, NP_RETURN_HOME, NP_OPEN_FROM_HOME, true,
                                 0.0f, 30u);

    uint32_t ipc_before = fake.ipc_count;
    struct touch_event down_up = {TOUCH_EVENT_DOWN, 336, 220, 100ull};
    struct touch_event move_up1 = {TOUCH_EVENT_MOVE, 336, 170, 130ull};
    struct touch_event move_up2 = {TOUCH_EVENT_MOVE, 330, 125, 160ull};
    struct touch_event up_up = {TOUCH_EVENT_UP, 330, 125, 190ull};
    app_handle_touch_event(&runtime, &down_up);
    app_handle_touch_event(&runtime, &move_up1);
    app_handle_touch_event(&runtime, &move_up2);
    app_handle_touch_event(&runtime, &up_up);

    TEST_ASSERT_TRUE(runtime.volume_level > 30u);
    TEST_ASSERT_EQ_U32(runtime.volume_level, runtime.now_playing.volume_level);
    TEST_ASSERT_TRUE(runtime.now_playing.volume_hud_active);

    char expected_ipc[16];
    snprintf(expected_ipc, sizeof(expected_ipc), "0715000C%04X",
             (unsigned)runtime.volume_level);
    bool found_volume_ipc = false;
    for (uint32_t idx = ipc_before; idx < fake.ipc_count; idx++) {
        if (strcmp(fake.ipc_messages[idx], expected_ipc) == 0) {
            found_volume_ipc = true;
        }
    }
    TEST_ASSERT_TRUE(found_volume_ipc);

    uint8_t peak_volume = runtime.volume_level;
    struct touch_event down_dn = {TOUCH_EVENT_DOWN, 330, 125, 220ull};
    struct touch_event move_dn1 = {TOUCH_EVENT_MOVE, 336, 180, 250ull};
    struct touch_event move_dn2 = {TOUCH_EVENT_MOVE, 336, 235, 280ull};
    struct touch_event up_dn = {TOUCH_EVENT_UP, 336, 235, 310ull};
    app_handle_touch_event(&runtime, &down_dn);
    app_handle_touch_event(&runtime, &move_dn1);
    app_handle_touch_event(&runtime, &move_dn2);
    app_handle_touch_event(&runtime, &up_dn);
    TEST_ASSERT_TRUE(runtime.volume_level < peak_volume);

    runtime.max_volume = 60u;
    runtime.volume_level = 58u;
    runtime.now_playing.volume_level = 58u;
    app_handle_touch_event(&runtime, &down_up);
    app_handle_touch_event(&runtime, &move_up1);
    app_handle_touch_event(&runtime, &move_up2);
    app_handle_touch_event(&runtime, &up_up);
    TEST_ASSERT_TRUE(runtime.volume_level <= 60u);

    app_destroy(&runtime);
}

static void test_playlist_keyboard_end_to_end(void) {
    struct fake_platform_context fake;
    struct platform_operations platform;
    struct app_runtime runtime;
    init_fake_platform(&fake, &platform);
    app_initialize(&runtime, &platform);
    runtime.state = UI_STATE_HOME;

    char db_dir[128];
    snprintf(db_dir, sizeof(db_dir), "/tmp/dialos_app_pl_%d", (int)getpid());
    mkdir(db_dir, 0755);
    TEST_ASSERT_TRUE(library_db_open(&runtime.library_db, db_dir));
    runtime.library_db_open_ok = true;
    int64_t t1 = 0;
    struct library_db_track_input trk = {
        .path = "/m/1.flac", .audio_fingerprint = 11u, .file_size_bytes = 100u,
        .mtime_seconds = 100, .format_kind = LIBRARY_FORMAT_FLAC, .title = "Song 1",
        .artist = "Art", .album_artist = "Art", .album = "Alb", .genre = "Pop",
        .track_number = 1u, .duration_seconds = 120u, .added_at_seconds = 100,
    };
    TEST_ASSERT_TRUE(library_db_upsert_track(&runtime.library_db, &trk, 0, &t1));
    TEST_ASSERT_TRUE(library_db_recompute_aggregates(&runtime.library_db, NULL, 0u, NULL));
    library_controller_refresh_catalog_views(&runtime.library);

    /* Open Library -> Playlists -> tap bottom-right + ADD arc */
    runtime.home.active_screen = ACTIVE_SCREEN_LIBRARY_SHELL;
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_DOWN, 244, 152, 1000ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_UP, 244, 152, 1040ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_DOWN, 232, 332, 1100ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_UP, 232, 332, 1140ull});
    TEST_ASSERT_TRUE(runtime.keyboard.active);
    TEST_ASSERT_EQ_I32(APP_KBD_CREATE_PLAYLIST, runtime.keyboard_purpose);

    /* Type 'A' via 1-stroke (S0 center -> bloom key 0) and confirm */
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_DOWN, 47, 151, 1200ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_MOVE, 142, 151, 1220ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_UP, 142, 151, 1240ull});
    TEST_ASSERT_EQ_STR("A", runtime.keyboard.text);
    TEST_ASSERT_TRUE(runtime.keyboard.status.is_valid);
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_DOWN, 180, 188, 1300ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_UP, 180, 188, 1340ull});
    TEST_ASSERT_FALSE(runtime.keyboard.active);
    TEST_ASSERT_TRUE(library_db_playlist_name_exists(&runtime.library_db, "A", 0));

    /* Duplicate name is blocked in on_change */
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_DOWN, 232, 332, 1400ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_UP, 232, 332, 1440ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_DOWN, 47, 151, 1500ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_MOVE, 142, 151, 1520ull});
    app_handle_touch_event(&runtime, &(struct touch_event){TOUCH_EVENT_UP, 142, 151, 1540ull});
    TEST_ASSERT_FALSE(runtime.keyboard.status.is_valid);
    TEST_ASSERT_TRUE(runtime.keyboard.status.is_alert);
    TEST_ASSERT_EQ_STR("NAME ALREADY EXISTS", runtime.keyboard.status.message);

    app_destroy(&runtime);
    char rm_cmd[160];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf \"%s\"", db_dir);
    (void)system(rm_cmd);
}

static void test_queue_gesture_frame_logging(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    struct app_runtime runtime;
    init_fake_platform(&fake, &operations);
    app_initialize(&runtime, &operations);
    struct inbound_ipc_message ready = make_aa24_message(0u, 2u, 140u);
    app_handle_ipc_message(&runtime, &ready);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    runtime.home.active_screen = ACTIVE_SCREEN_NOW_PLAYING_SHELL;
    runtime.playback.has_active_track = true;
    runtime.now_playing_entered_from_home = true;
    runtime.now_playing.queue_sheet_open = true;
    struct touch_event gesture[] = {
        {TOUCH_EVENT_DOWN, 180, 30, 100}, {TOUCH_EVENT_MOVE, 330, 180, 150},
        {TOUCH_EVENT_MOVE, 180, 330, 200}, {TOUCH_EVENT_UP, 180, 330, 250}
    };
    for (size_t sample = 0; sample < sizeof(gesture) / sizeof(gesture[0]); sample++) {
        app_handle_touch_event(&runtime, &gesture[sample]);
        fake.now_ns += sample == 2u ? 40u * NANOSECONDS_PER_MILLISECOND : BOOT_FRAME_PERIOD_NS;
        app_handle_tick(&runtime, fake.now_ns);
    }
    fake.now_ns += HOME_PERF_LOG_INTERVAL_MS * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_TRUE(runtime.composition_pixels != NULL);
    TEST_ASSERT_TRUE(memcmp(runtime.composition_pixels, fake.pixels, sizeof(fake.pixels)) == 0);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "TOUCH now_playing down") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "TOUCH now_playing up") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "phase=queue_rim frames=2 max_gap_ms=40 ") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "PERF queue_layers phase=queue_rim frames=2 ") != NULL);
    const char *engage = strstr(fake.log_output, "TOUCH now_playing engage");
    TEST_ASSERT_TRUE(engage != NULL);
    TEST_ASSERT_TRUE(strstr(engage + 1, "TOUCH now_playing engage") == NULL);
    app_destroy(&runtime);
}

static void test_power_wake_resets_perf_window_counters(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);

    struct inbound_ipc_message aa24 = make_aa24_message(0u, 2u, 140u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);

    /* Accumulate ~2000 ms of Home frames (< 5000 ms PERF flush interval) */
    advance_runtime_ticks(&runtime, &fake, 2000u);
    TEST_ASSERT_TRUE(runtime.perf_window_frames >= 100u);

    /* Lock -> sleep 1000 ms -> wake must reset perf_window_frames before wake render */
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_LOCKED, runtime.state);
    advance_runtime_ticks(&runtime, &fake, 1000u);
    app_handle_button_action(&runtime, BUTTON_ACTION_POWER_SHORT);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);

    TEST_ASSERT_TRUE(runtime.perf_window_frames <= 1u);
    TEST_ASSERT_EQ_U32(0u, runtime.perf_window_slow_frames);

    app_destroy(&runtime);
}

static void test_albums_performance_logs_breakdown_of_longest_frame_interval(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    struct inbound_ipc_message aa24 = make_aa24_message(0u, 2u, 140u);
    app_handle_ipc_message(&runtime, &aa24);
    advance_runtime_ticks(&runtime, &fake, 9850u);
    TEST_ASSERT_EQ_I32(UI_STATE_HOME, runtime.state);

    advance_runtime_ticks(&runtime, &fake, 1100u);
    runtime.home.active_screen = ACTIVE_SCREEN_LIBRARY_SHELL;
    runtime.library.view_stack[0].kind = LIB_VIEW_ALBUMS;
    runtime.library.pointer_mode = LIB_PTR_CRATE;
    fake.now_ns += BOOT_FRAME_PERIOD_NS;
    app_handle_tick(&runtime, fake.now_ns);
    runtime.library.view_stack[0].scroll_position = 0.5f;

    fake.present_duration_ns = 2u * NANOSECONDS_PER_MILLISECOND;
    fake.now_ns += 128u * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);

    runtime.library.pointer_mode = LIB_PTR_ARC_SCROLL;
    runtime.library.view_stack[0].scroll_position = 1.25f;
    fake.present_duration_ns = 25u * NANOSECONDS_PER_MILLISECOND;
    fake.now_ns += 20u * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);

    fake.present_duration_ns = 0u;
    runtime.keyboard.active = true;
    fake.now_ns = runtime.perf_window_start_ns +
                  HOME_PERF_LOG_INTERVAL_MS * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);

    const char *albums = strstr(fake.log_output, "PERF albums ");
    TEST_ASSERT_TRUE(albums != NULL);
    TEST_ASSERT_TRUE(strstr(albums, "artwork_disk_ms=0 draw_ms=0 present_ms=2") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, "keyboard_frames=1") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, " revision=") != NULL);
    TEST_ASSERT_TRUE(strstr(fake.log_output, " albums_prefetch=") != NULL);
    const char *context = strstr(albums, "PERF albums_context ");
    TEST_ASSERT_TRUE(context != NULL);
    TEST_ASSERT_TRUE(strstr(context, "pointer=2 scroll_delta_milli=500") != NULL);
    TEST_ASSERT_TRUE(strstr(context, "disk_attempts=0 disk_hits=0 overlay_ms=0") != NULL);

    fake.now_ns += HOME_PERF_LOG_INTERVAL_MS * NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_TRUE(strstr(albums + 1, "PERF albums ") == NULL);
    app_destroy(&runtime);
}

static void test_boot_frame_overrun_resumes_without_extra_sleep(void) {
    struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    struct app_runtime runtime;
    app_initialize(&runtime, &operations);

    fake.present_duration_ns = BOOT_FRAME_PERIOD_NS;
    fake.now_ns = runtime.next_frame_ns;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_I32(0, app_compute_poll_timeout_ms(&runtime, fake.now_ns));

    fake.present_duration_ns = BOOT_FRAME_PERIOD_NS + NANOSECONDS_PER_MILLISECOND;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_EQ_I32(0, app_compute_poll_timeout_ms(&runtime, fake.now_ns));

    fake.present_duration_ns = 0;
    app_handle_tick(&runtime, fake.now_ns);
    TEST_ASSERT_TRUE(app_compute_poll_timeout_ms(&runtime, fake.now_ns) > 0);
}

static void test_quick_seek_frame_buffer_matches_direct_render(void) {
    static struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    enum { DISPLAY_STRIDE_PIXELS = SCREEN_WIDTH + 8u };
    static uint32_t display_pixels[DISPLAY_STRIDE_PIXELS * SCREEN_HEIGHT];
    static uint32_t direct_pixels[DISPLAY_STRIDE_PIXELS * SCREEN_HEIGHT];
    const uint32_t padding = 0xDEADBEEFu;
    fake.surface_pixels = display_pixels;
    fake.surface_stride_pixels = DISPLAY_STRIDE_PIXELS;

    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    runtime.state = UI_STATE_HOME;
    runtime.home.active_screen = ACTIVE_SCREEN_LIBRARY_SHELL;
    runtime.library.view_stack[0].kind = LIB_VIEW_ALBUMS;
    runtime.library.pointer_mode = LIB_PTR_LETTER_SEARCH;
    runtime.library.seek_anchor_count = 3u;
    runtime.library.seek_anchor_index = 1;
    snprintf(runtime.library.seek_anchors[0].primary,
             sizeof(runtime.library.seek_anchors[0].primary), "A");
    snprintf(runtime.library.seek_anchors[1].primary,
             sizeof(runtime.library.seek_anchors[1].primary), "M");
    snprintf(runtime.library.seek_anchors[2].primary,
             sizeof(runtime.library.seek_anchors[2].primary), "Z");
    runtime.library.seek_anchors[1].is_favorite = true;

    const enum appearance_mode modes[] = {APPEARANCE_MODE_DARK, APPEARANCE_MODE_LIGHT};
    const float fade_levels[] = {0.015f, 0.25f, 0.63f, 1.0f};
    const struct framebuffer_surface direct_surface = {direct_pixels, DISPLAY_STRIDE_PIXELS};
    bool matched = true;
    bool drew_after_allocation_failure = false;
    runtime.composition_allocation_attempted = true;
    for (uint32_t mode = 0u; mode < sizeof(modes) / sizeof(modes[0]); mode++) {
        runtime.appearance_mode = modes[mode];
        for (uint32_t frame = 0u; frame < sizeof(fade_levels) / sizeof(fade_levels[0]); frame++) {
            for (uint32_t pixel = 0u; pixel < DISPLAY_STRIDE_PIXELS * SCREEN_HEIGHT; pixel++) {
                display_pixels[pixel] = padding;
                direct_pixels[pixel] = padding;
            }
            runtime.library.seek_hud_alpha = fade_levels[frame];
            runtime.library.rim_slice_pulls[frame] = 0.15f;
            runtime.library.rim_slice_pulls[frame + 1u] = 0.7f;
            runtime.library.rim_slice_pulls[frame + 2u] = 1.0f;
            fake.now_ns += BOOT_FRAME_PERIOD_NS;
            runtime.next_frame_ns = fake.now_ns;
            runtime.last_home_tick_ns = fake.now_ns;
            app_handle_tick(&runtime, fake.now_ns);
            if (mode == 0u && frame == 0u) {
                drew_after_allocation_failure = runtime.composition_pixels == NULL;
                runtime.composition_allocation_attempted = false;
            }

            struct home_render_snapshot snapshot;
            home_controller_get_snapshot(&runtime.home, runtime.appearance_mode, &snapshot);
            render_draw_home_with_library_frame(&direct_surface, &snapshot, &runtime.library);
            matched = matched &&
                      memcmp(display_pixels, direct_pixels, sizeof(display_pixels)) == 0;
        }
    }

    bool buffered = runtime.composition_pixels != NULL;
    app_destroy(&runtime);
    TEST_ASSERT_TRUE(drew_after_allocation_failure);
    TEST_ASSERT_TRUE(buffered);
    TEST_ASSERT_TRUE(matched);
    TEST_ASSERT_TRUE(runtime.composition_pixels == NULL);
}

static bool write_seek_test_cover(struct library_cover_cache *cache, uint64_t album_uid) {
    char cover_path[400];
    if (!library_cover_cache_format_shard_path(cache, album_uid, cover_path, sizeof(cover_path))) {
        return false;
    }
    FILE *cover = fopen(cover_path, "wb");
    if (cover == NULL) {
        return false;
    }
    uint16_t pixels[LIBRARY_COVER_PIXEL_COUNT];
    for (uint32_t pixel = 0u; pixel < LIBRARY_COVER_PIXEL_COUNT; pixel++) {
        pixels[pixel] = (uint16_t)(album_uid * (pixel + 1u));
    }
    size_t written = fwrite(pixels, sizeof(*pixels), LIBRARY_COVER_PIXEL_COUNT, cover);
    return fclose(cover) == 0 && written == LIBRARY_COVER_PIXEL_COUNT;
}

static void render_seek_test_tick(struct app_runtime *runtime, struct fake_platform_context *fake) {
    fake->now_ns += BOOT_FRAME_PERIOD_NS;
    runtime->next_frame_ns = fake->now_ns;
    runtime->last_home_tick_ns = fake->now_ns;
    app_handle_tick(runtime, fake->now_ns);
}

static void test_queue_preview_ready_before_track_selection(void) {
    static struct fake_platform_context fake;
    struct platform_operations operations;
    struct app_runtime runtime;
    init_fake_platform(&fake, &operations);
    app_initialize(&runtime, &operations);
    runtime.state = UI_STATE_HOME;
    runtime.hardware.sd_mounted = true;
    runtime.home.active_screen = ACTIVE_SCREEN_NOW_PLAYING_SHELL;
    runtime.now_playing_entered_from_home = true;
    runtime.playback.has_active_track = true;
    runtime.playback.active_track.album_uid = 1u;
    runtime.playback.queue_total = 2u;
    runtime.now_playing.queue_sheet_open = true;
    runtime.now_playing.queue_window_count = 2u;
    runtime.now_playing.queue_window[1].uid = 2u;

    char directory[] = "/tmp/dialos_queue_preview_XXXXXX";
    TEST_ASSERT_TRUE(mkdtemp(directory) != NULL);
    char shard_directory[sizeof(directory) + sizeof("/00")];
    snprintf(shard_directory, sizeof(shard_directory), "%s/00", directory);
    TEST_ASSERT_EQ_I32(0, mkdir(shard_directory, 0755));
    library_cover_cache_set_directory(&runtime.library_covers, directory);
    TEST_ASSERT_TRUE(write_seek_test_cover(&runtime.library_covers, 2u));
    uint32_t size = 0u;
    const uint16_t *preview = NULL;
    const struct timespec wait = {.tv_nsec = NANOSECONDS_PER_MILLISECOND};
    for (uint32_t attempt = 0; attempt < 100u && preview == NULL; attempt++) {
        render_seek_test_tick(&runtime, &fake);
        preview = now_playing_media_get_active_cover(&runtime.now_playing_media, 2u,
                                                     &runtime.library_covers, &size);
        if (preview == NULL) {
            nanosleep(&wait, NULL);
        }
    }
    bool matched = preview != NULL && preview[0] == 2u && size == LIBRARY_COVER_SIZE_PX;
    char cover_path[400];
    library_cover_cache_format_shard_path(&runtime.library_covers, 2u, cover_path, sizeof(cover_path));
    app_destroy(&runtime);
    unlink(cover_path);
    rmdir(shard_directory);
    rmdir(directory);
    TEST_ASSERT_TRUE(matched);
}

static void assert_seek_jump_uses_predicted_covers(bool backwards, bool skip_anchor) {
    static struct fake_platform_context fake;
    struct platform_operations operations;
    init_fake_platform(&fake, &operations);
    struct app_runtime runtime;
    app_initialize(&runtime, &operations);
    runtime.state = UI_STATE_HOME;
    runtime.appearance_mode = backwards ? APPEARANCE_MODE_LIGHT : APPEARANCE_MODE_DARK;
    runtime.home.active_screen = ACTIVE_SCREEN_LIBRARY_SHELL;

    char covers_directory[] = "/tmp/dialos_seek_covers_XXXXXX";
    TEST_ASSERT_TRUE(mkdtemp(covers_directory) != NULL);
    char shard_directory[sizeof(covers_directory) + sizeof("/00")];
    snprintf(shard_directory, sizeof(shard_directory), "%s/00", covers_directory);
    TEST_ASSERT_EQ_I32(0, mkdir(shard_directory, 0755));
    library_cover_cache_set_directory(&runtime.library_covers, covers_directory);
    for (uint64_t album_uid = 1u; album_uid <= 9u; album_uid++) {
        TEST_ASSERT_TRUE(write_seek_test_cover(&runtime.library_covers, album_uid));
    }

    struct library_controller *library = &runtime.library;
    struct library_view_frame *albums = &library->view_stack[0];
    albums->kind = LIB_VIEW_ALBUMS;
    albums->item_count = 60u;
    library->viewport_count = 2u;
    library->pointer_mode = LIB_PTR_ARC_SCROLL;
    library->seek_hud_alpha = 1.0f;
    library->seek_anchor_count = 4u;
    library->seek_anchor_index = 0;
    library->seek_anchors[1] = (struct library_seek_anchor){
        .first_item_index = 14u, .cover_album_uids = {2u, 1u, 3u}};
    library->seek_anchors[2] = (struct library_seek_anchor){
        .first_item_index = 30u, .cover_album_uids = {8u, 7u, 9u}};
    library->seek_anchors[3] = (struct library_seek_anchor){
        .first_item_index = 46u, .cover_album_uids = {5u, 4u, 6u}};
    const float advance_arc = LIBRARY_SEEK_THRESHOLD_RADIANS * 0.8f;
    library->arc_signed_sweep = backwards ? -advance_arc : advance_arc;

    uint64_t sentinel = backwards ? 3u : 6u;
    const struct timespec prefetch_wait = {.tv_nsec = NANOSECONDS_PER_MILLISECOND};
    bool predictions_completed = false;
    for (uint32_t attempt = 0u; attempt < 500u && !predictions_completed; attempt++) {
        render_seek_test_tick(&runtime, &fake);
        predictions_completed =
            library_cover_cache_take_prefetched(&runtime.library_covers, sentinel) != NULL;
        if (!predictions_completed) {
            nanosleep(&prefetch_wait, NULL);
        }
    }

    uint32_t destination = skip_anchor ? 2u : (backwards ? 3u : 1u);
    const struct library_seek_anchor *anchor = &library->seek_anchors[destination];
    library->pointer_mode = LIB_PTR_LETTER_SEARCH;
    library->seek_anchor_index = (int32_t)destination;
    albums->target_index = (int32_t)anchor->first_item_index;
    albums->scroll_position = (float)anchor->first_item_index;
    /* The viewport worker has not yet published the jump's destination rows. */
    render_seek_test_tick(&runtime, &fake);
    library->pointer_mode = LIB_PTR_NONE;
    render_seek_test_tick(&runtime, &fake);
    library->viewport_generation++;
    library->viewport_start = anchor->first_item_index - 1u;
    library->viewport_count = 3u;
    for (uint32_t row = 0u; row < library->viewport_count; row++) {
        uint64_t album_uid = anchor->cover_album_uids[row == 0u ? 1u : (row == 1u ? 0u : 2u)];
        library->viewport_rows[row] =
            (struct library_db_row){.id = (int64_t)album_uid, .uid = album_uid,
                                    .cover_source_kind = LIBRARY_COVER_SIDECAR};
    }
    render_seek_test_tick(&runtime, &fake);
    uint32_t prefetch_hits = runtime.perf_window_albums_prefetch_hits;
    uint32_t disk_hits = runtime.library_covers.window_disk_hits;

    library_cover_cache_clear(&runtime.library_covers);
    static uint32_t direct_pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    struct home_render_snapshot snapshot;
    home_controller_get_snapshot(&runtime.home, runtime.appearance_mode, &snapshot);
    const struct framebuffer_surface direct_surface = {direct_pixels, SCREEN_WIDTH};
    render_draw_home_with_library_frame(&direct_surface, &snapshot, library);
    bool matched = memcmp(fake.pixels, direct_pixels, sizeof(fake.pixels)) == 0;
    uint32_t direct_disk_hits = runtime.library_covers.window_disk_hits;

    for (uint64_t album_uid = 1u; album_uid <= 9u; album_uid++) {
        (void)library_cover_cache_unlink_album(&runtime.library_covers, album_uid);
    }
    app_destroy(&runtime);
    rmdir(shard_directory);
    rmdir(covers_directory);

    TEST_ASSERT_TRUE(predictions_completed);
    TEST_ASSERT_EQ_U32(skip_anchor ? 0u : 3u, prefetch_hits);
    TEST_ASSERT_EQ_U32(skip_anchor ? 3u : 0u, disk_hits);
    TEST_ASSERT_EQ_U32(3u, direct_disk_hits);
    TEST_ASSERT_TRUE(matched);
}

static void test_quick_seek_prefetch_survives_viewport_handoff(void) {
    assert_seek_jump_uses_predicted_covers(false, false);
    assert_seek_jump_uses_predicted_covers(true, false);
    assert_seek_jump_uses_predicted_covers(false, true);
}

void run_app_tests(void) {
    RUN_TEST(test_boot_frame_overrun_resumes_without_extra_sleep);
    printf("Suite: app\n");
    RUN_TEST(test_crash_context_lifecycle);
    RUN_TEST(test_sqlite_crash_context_during_step);
    RUN_TEST(test_crash_formatting_and_count_parsing);
    RUN_TEST(test_crash_atomic_files_and_readonly_fallback);
    RUN_TEST(test_crash_log_line_formatting_and_append);
    RUN_TEST(test_platform_awake_target_ignores_stock_aa24_value);
    RUN_TEST(test_brightness_correction_retries_after_locked_report_and_wake);
    RUN_TEST(test_nominal_boot_aa24_retry_and_a607);
    RUN_TEST(test_warning_timeout_and_late_recovery);
    RUN_TEST(test_aa22_delayed_sd_probes_and_stability_reset);
    RUN_TEST(test_volume_lock_wake_ordering_and_shutdown);
    RUN_TEST(test_failed_wake_presentation_retries_trace_marker);
    RUN_TEST(test_crash_screen_gate_and_ipc_ignoring);
    RUN_TEST(test_home_touch_appearance_persistence_and_live_telemetry);
    RUN_TEST(test_warning_tap_to_retry_recovery);
    RUN_TEST(test_boot_large_stall_delta_does_not_skip_signal_lock_and_handoff);
    RUN_TEST(test_persistent_event_and_performance_logging);
    RUN_TEST(test_boot_presents_frames_during_database_open);
    RUN_TEST(test_card_removal_during_database_open);
    RUN_TEST(test_failed_boot_catalog_open_reaches_home);
    RUN_TEST(test_library_boot_scan_playback_and_sd_hotswap);
    RUN_TEST(test_boot_cover_precache_defers_past_wake_and_recovers_sd_flicker);
    RUN_TEST(test_warm_boot_delta_check_runs_in_boot_and_preserves_home_counts);
    RUN_TEST(test_now_playing_global_buttons_locked_and_volume_hud);
    RUN_TEST(test_now_playing_persistence_across_reboot_and_resume_seek);
    RUN_TEST(test_now_playing_bezel_volume_swipe_updates_runtime_and_ipc);
    RUN_TEST(test_playlist_keyboard_end_to_end);
    RUN_TEST(test_queue_preview_ready_before_track_selection);
    RUN_TEST(test_queue_gesture_frame_logging);
    RUN_TEST(test_power_wake_resets_perf_window_counters);
    RUN_TEST(test_albums_performance_logs_breakdown_of_longest_frame_interval);
    RUN_TEST(test_quick_seek_frame_buffer_matches_direct_render);
    RUN_TEST(test_quick_seek_prefetch_survives_viewport_handoff);
}
