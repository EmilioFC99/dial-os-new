#ifndef DIALOS_APP_H
#define DIALOS_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_sequence.h"
#include "home_screen.h"
#include "keyboard_controller.h"
#include "library_controller.h"
#include "library_cover_cache.h"
#include "library_db.h"
#include "library_scanner.h"
#include "logger.h"
#include "now_playing_controller.h"
#include "now_playing_media.h"
#include "platform.h"
#include "playback_engine.h"
#include "protocol.h"
#include "theme.h"

struct crash_record {
    int32_t signal_number;
    uint64_t fault_address;
    uint64_t program_counter;
    uint64_t return_address;
    uint64_t uptime_ms;
    int32_t ui_state;
    uint32_t crash_count;
    uint32_t operation_id;
    uint32_t query_id;
    uint32_t thread_id;
};

enum ui_screen_state {
    UI_STATE_BOOT_ANIMATION = 0,
    UI_STATE_WARNING = 1,
    UI_STATE_HOME = 2,
    UI_STATE_LOCKED = 3,
    UI_STATE_CRASH_SCREEN = 4,
    UI_STATE_SHUTTING_DOWN = 5
};
#define UI_STATE_READY UI_STATE_HOME

enum app_keyboard_purpose {
    APP_KBD_NONE = 0,
    APP_KBD_CREATE_PLAYLIST = 1,
    APP_KBD_RENAME_PLAYLIST = 2,
    APP_KBD_CREATE_PLAYLIST_AND_ADD_TRACK = 3
};

enum now_playing_frame_phase {
    NOW_PLAYING_OUTSIDE_QUEUE,
    NOW_PLAYING_QUEUE_REST,
    NOW_PLAYING_QUEUE_TOUCH,
    NOW_PLAYING_QUEUE_RIM,
    NOW_PLAYING_PHASE_COUNT
};

struct now_playing_frame_timing {
    uint32_t queue_layer_frames;
    uint64_t total_vinyl_nanoseconds;
    uint64_t total_queue_sheet_nanoseconds;
    uint64_t longest_render_nanoseconds;
    uint64_t longest_render_uptime_ms;
    uint64_t longest_render_vinyl_nanoseconds;
    uint64_t longest_render_sheet_nanoseconds;
    uint32_t max_gap_ms;
    uint32_t frames;
    uint32_t slow_frames;
    uint32_t total_render_ms;
    uint32_t max_tick_ms;
};

struct albums_frame_timing {
    uint64_t presented_nanoseconds;
    uint64_t interval_nanoseconds;
    uint64_t before_draw_nanoseconds;
    uint64_t artwork_disk_nanoseconds;
    uint64_t draw_nanoseconds;
    uint64_t present_nanoseconds;
    uint64_t cover_request_nanoseconds;
    uint64_t crate_nanoseconds;
    uint64_t overlay_nanoseconds;
    uint64_t seek_copy_nanoseconds;
    uint32_t prefetch_hits;
    uint32_t disk_attempts;
    uint32_t disk_hits;
    enum library_pointer_mode pointer_mode;
    enum library_bloom_direction bloom_direction;
    int64_t scroll_delta_milli;
    bool tracks_scroll_delta;
    bool sort_overlay;
    bool seek_overlay;
    bool seek_buffered;
    bool quick_actions_overlay;
    bool arc_overlay;
    bool transitioning;
};

struct app_runtime {
    const struct platform_operations *platform;
    enum ui_screen_state state;
    uint32_t initial_crash_count;
    bool crash_count_reset_done;
    uint64_t startup_ns;
    uint64_t next_frame_ns;
    uint64_t ready_entered_ns;
    uint64_t last_battery_poll_ns;
    uint64_t next_ipc_retry_ns;
    uint64_t next_brightness_retry_ns;
    uint64_t sd_followup_first_ns;
    uint64_t sd_followup_second_ns;
    bool sd_followup_first_pending;
    bool sd_followup_second_pending;
    struct boot_controller boot;
    struct home_controller home;
    struct library_db library_db;
    bool library_db_open_ok;
    struct library_db_scanner library_scanner;
    struct library_cover_cache library_covers;
    struct library_controller library;
    struct playback_engine playback;
    struct now_playing_media now_playing_media;
    struct now_playing_controller now_playing;
    struct keyboard_controller keyboard;
    enum app_keyboard_purpose keyboard_purpose;
    int64_t keyboard_target_id;
    bool keyboard_return_to_now_playing;
    bool boot_player_configured;
    bool playback_state_restored;
    bool persistence_dirty;
    uint64_t persistence_dirty_since_ns;
    bool now_playing_entered_from_home;
    char last_synced_track_path[LIBRARY_DB_PATH_BYTES];
    bool library_scan_started;
    bool library_scan_finished_handled;
    bool library_prev_sd_mounted;
    bool library_hub_reset_on_dive;
    bool boot_cover_precache_started;
    uint64_t cover_precache_start_ns;
    uint64_t boot_last_sd_probe_ns;
    uint64_t boot_sd_missing_since_ns;
    uint64_t boot_last_precache_log_ns;
    uint32_t m3u_sequence;
    bool boot_catalog_timing_active;
    uint64_t boot_catalog_max_gap_ns;
    uint64_t last_boot_presented_ns;
    uint64_t last_boot_tick_ns;
    uint64_t last_home_tick_ns;
    enum appearance_mode appearance_mode;
    uint32_t animation_frames;
    uint32_t animation_fps_x10;
    uint32_t max_frame_ms;
    uint32_t home_frames;
    uint32_t home_fps_x10;
    uint32_t home_max_frame_ms;
    struct event_logger logger;
    bool home_entry_logged;
    uint64_t perf_window_start_ns;
    uint32_t perf_window_frames;
    uint32_t perf_window_keyboard_frames;
    uint32_t perf_window_total_frame_ms;
    uint32_t perf_window_max_frame_ms;
    uint32_t perf_window_max_tick_ms;
    uint32_t perf_window_max_cover_ms;
    uint32_t perf_window_slow_frames;
    uint64_t last_home_presentation_nanoseconds;
    struct albums_frame_timing longest_albums_frame;
    struct now_playing_frame_timing now_playing_timings[NOW_PLAYING_PHASE_COUNT];
    uint32_t perf_window_albums_prefetch_hits;
    uint32_t perf_window_albums_disk_hits;
    uint64_t last_albums_view_generation;
    float last_albums_scroll_position;
    bool has_last_albums_scroll_position;
    uint32_t *quick_seek_frame_pixels;
    bool quick_seek_frame_allocation_attempted;
    float albums_prefetch_scroll_position;
    bool albums_prefetch_backwards;
    int32_t seek_cover_prediction_anchor;
    bool seek_cover_prediction_active;
    bool seek_cover_prediction_backwards;
    uint64_t last_slow_frame_log_ns;
    enum boot_phase last_logged_boot_phase;
    enum active_screen_id last_logged_home_screen;
    float last_logged_launch_target;
    uint64_t cached_sd_free_megabytes;
    bool cached_sd_free_valid;
    enum home_playback_mode non_storage_playback_mode;
    bool warning_retry_pressed;
    int32_t warning_retry_start_x;
    int32_t warning_retry_start_y;
    uint64_t takeover_ms;
    uint64_t aa24_ms;
    bool aa24_received;
    bool pending_disable_idle_poweroff;
    uint32_t disable_idle_poweroff_attempts;
    uint32_t brightness_correction_attempts;
    bool idle_poweroff_disabled;
    bool a607_resent_disable;
    uint8_t volume_level;
    uint8_t max_volume;
    uint8_t awake_brightness;
    uint8_t stock_brightness_reported;
    bool stock_brightness_reported_available;
    bool pending_brightness_correction;
    uint8_t requested_brightness;
    bool backlight_wake_presentation_pending;
    bool backlight_wake_settled_pending;
    bool home_first_presentation_logged;
    bool backlight_trace_finished;
    struct hardware_status hardware;
    bool shutting_down;
};

/* Async-signal-safe portable crash formatting and atomic POSIX storage helpers */
size_t crash_format_record(const struct crash_record *record,
                           char *output_buffer, size_t buffer_capacity);
uint32_t crash_parse_count(const char *count_text, size_t text_length);
size_t crash_format_count(uint32_t crash_count,
                          char *output_buffer, size_t buffer_capacity);
bool crash_should_enter_screen(uint32_t crash_count);
uint32_t crash_increment_count_file(const char *count_path, const char *temp_path);
bool crash_write_log_atomic(const struct crash_record *record, bool sd_mounted,
                            const char *directory_path, const char *temp_path,
                            const char *final_path);
size_t crash_format_log_line(const struct crash_record *record,
                             char *output_buffer, size_t buffer_capacity);
bool crash_append_log_line(const struct crash_record *record, bool sd_mounted,
                           const char *directory_path, const char *log_path);

/* Phase 1 runtime state machine */
void app_initialize(struct app_runtime *runtime, const struct platform_operations *platform);
void app_destroy(struct app_runtime *runtime);
void app_handle_ipc_message(struct app_runtime *runtime, const struct inbound_ipc_message *message);
void app_handle_button_action(struct app_runtime *runtime, enum physical_button_action action);
void app_handle_touch_event(struct app_runtime *runtime, const struct touch_event *event);
void app_handle_tick(struct app_runtime *runtime, uint64_t now_ns);
int32_t app_compute_poll_timeout_ms(const struct app_runtime *runtime, uint64_t now_ns);
bool app_is_shutting_down(const struct app_runtime *runtime);

#endif
