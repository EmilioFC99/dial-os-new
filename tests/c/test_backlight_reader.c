#include "test_runner.h"

#include "backlight_reader.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static bool write_attribute(const char *attribute_path, const char *attribute_text) {
    int attribute_fd = open(attribute_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (attribute_fd < 0) {
        return false;
    }
    size_t text_length = strlen(attribute_text);
    ssize_t bytes_written = write(attribute_fd, attribute_text, text_length);
    close(attribute_fd);
    return bytes_written == (ssize_t)text_length;
}

static void test_effective_awake_level_scales_from_reported_maximum(void) {
    TEST_ASSERT_EQ_U32(0u, backlight_effective_level(0u, 255u));
    TEST_ASSERT_EQ_U32(34u, backlight_effective_level(1u, 40u));
    TEST_ASSERT_EQ_U32(217u, backlight_effective_level(1u, 255u));
    TEST_ASSERT_EQ_U32(1u, backlight_effective_level(1u, 1u));
    TEST_ASSERT_EQ_U32(2u, backlight_effective_level(1u, 2u));
    TEST_ASSERT_EQ_U32(3u, backlight_effective_level(1u, 3u));
    TEST_ASSERT_EQ_U32(3u, backlight_effective_level(1u, 4u));
    TEST_ASSERT_EQ_U32(4u, backlight_effective_level(1u, 5u));
}

static void test_backlight_attributes_report_availability_and_raw_levels(void) {
    char configured_path[] = "/tmp/dialos-configured-XXXXXX";
    char driver_path[] = "/tmp/dialos-driver-XXXXXX";
    int configured_fd = mkstemp(configured_path);
    int driver_fd = mkstemp(driver_path);
    TEST_ASSERT_TRUE(configured_fd >= 0 && driver_fd >= 0);
    close(configured_fd);
    close(driver_fd);

    TEST_ASSERT_TRUE(write_attribute(configured_path, "0\n"));
    TEST_ASSERT_TRUE(write_attribute(driver_path, "0\n"));
    struct backlight_sample sample;
    backlight_read_sample(0u, configured_path, driver_path, &sample);
    TEST_ASSERT_TRUE(sample.configured_level.available);
    TEST_ASSERT_EQ_U32(0u, sample.configured_level.raw_pwm_level);
    TEST_ASSERT_TRUE(sample.driver_level.available);
    TEST_ASSERT_EQ_U32(0u, sample.driver_level.raw_pwm_level);

    TEST_ASSERT_TRUE(write_attribute(configured_path, "255\n"));
    TEST_ASSERT_TRUE(write_attribute(driver_path, "256\n"));
    backlight_read_sample(255u, configured_path, driver_path, &sample);
    TEST_ASSERT_TRUE(sample.configured_level.available);
    TEST_ASSERT_EQ_U32(255u, sample.configured_level.raw_pwm_level);
    TEST_ASSERT_FALSE(sample.driver_level.available);
    TEST_ASSERT_EQ_U32(255u, sample.requested_level);

    TEST_ASSERT_TRUE(write_attribute(configured_path, "malformed\n"));
    TEST_ASSERT_TRUE(write_attribute(driver_path, "12345678901234567890\n"));
    backlight_read_sample(17u, configured_path, driver_path, &sample);
    TEST_ASSERT_FALSE(sample.configured_level.available);
    TEST_ASSERT_FALSE(sample.driver_level.available);

    TEST_ASSERT_TRUE(write_attribute(configured_path, "23\n"));
    unlink(driver_path);
    backlight_read_sample(23u, configured_path, driver_path, &sample);
    TEST_ASSERT_TRUE(sample.configured_level.available);
    TEST_ASSERT_EQ_U32(23u, sample.configured_level.raw_pwm_level);
    TEST_ASSERT_FALSE(sample.driver_level.available);

    TEST_ASSERT_TRUE(write_attribute(driver_path, "17\n"));
    unlink(configured_path);
    backlight_read_sample(23u, configured_path, driver_path, &sample);
    TEST_ASSERT_FALSE(sample.configured_level.available);
    TEST_ASSERT_TRUE(sample.driver_level.available);
    unlink(driver_path);
}

void run_backlight_reader_tests(void) {
    printf("Suite: backlight reader\n");
    RUN_TEST(test_effective_awake_level_scales_from_reported_maximum);
    RUN_TEST(test_backlight_attributes_report_availability_and_raw_levels);
}
