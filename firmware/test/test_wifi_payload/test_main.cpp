// wifi_payload_parse: the usage server's JSON lands in the same UsageData the
// BLE path fills, and no data is never a zero.
//   pio test -d firmware -e native -f test_wifi_payload
#include <unity.h>
#include "payload.h"
#include "wifi_payload.h"

void setUp(void) {}
void tearDown(void) {}

static bool parse(const char* json, UsageData* d) { return wifi_payload_parse(json, d, nullptr, 0, nullptr); }

static void test_full_payload(void) {
    UsageData d;
    char updated[32];
    TEST_ASSERT_TRUE(wifi_payload_parse(
        "{\"session_pct\":42,\"weekly_pct\":63,\"session_reset_min\":95,"
        "\"weekly_reset_hours\":51,\"updated\":\"2026-01-31T12:00:00Z\"}",
        &d, updated, sizeof(updated), nullptr));
    TEST_ASSERT_TRUE(d.ok);
    TEST_ASSERT_TRUE(d.valid);
    TEST_ASSERT_TRUE(d.from_wifi);
    TEST_ASSERT_EQUAL_FLOAT(42, d.session_pct);
    TEST_ASSERT_EQUAL_FLOAT(63, d.weekly_pct);
    TEST_ASSERT_EQUAL_INT(95, d.session_reset_mins);
    TEST_ASSERT_EQUAL_INT(51 * 60, d.weekly_reset_mins);
    TEST_ASSERT_EQUAL_STRING("2026-01-31T12:00:00Z", updated);
}

// Everything the server doesn't send must read as absent, as in an empty BLE
// payload: a 0 would overwrite a setting the app saved.
static void test_other_fields_absent(void) {
    UsageData d, none;
    TEST_ASSERT_TRUE(parse("{\"session_pct\":1,\"weekly_pct\":2,\"lv\":5,\"b\":1,\"m\":\"x\"}", &d));
    TEST_ASSERT_TRUE(payload_parse("{}", &none, nullptr));
    TEST_ASSERT_EQUAL_INT(none.liveliness, d.liveliness);
    TEST_ASSERT_EQUAL_INT(none.rotation, d.rotation);
    TEST_ASSERT_EQUAL_INT(none.display_sleep, d.display_sleep);
    TEST_ASSERT_EQUAL_INT(none.btn_primary, d.btn_primary);
    TEST_ASSERT_EQUAL_INT(none.activity, d.activity);
    TEST_ASSERT_EQUAL_INT(-1, d.fable_pct);
    TEST_ASSERT_FALSE(d.has_theme);
    TEST_ASSERT_FALSE(d.beep);
    TEST_ASSERT_FALSE(d.replay);
    TEST_ASSERT_EQUAL_STRING("", d.alert_msg);
    TEST_ASSERT_EQUAL_STRING("", d.account);
}

static void test_no_data_is_not_zero(void) {
    static const char* const BAD[] = {
        "", "{", "<html>502 Bad Gateway</html>", "null", "[]", "{}",
        "{\"session_pct\":42}",
        "{\"weekly_pct\":63}",
        "{\"session_pct\":null,\"weekly_pct\":63}",
        "{\"session_pct\":\"42\",\"weekly_pct\":63}",
        "{\"session_pct\":-1,\"weekly_pct\":63}",
        "{\"session_pct\":42,\"weekly_pct\":false}",
    };
    for (const char* json : BAD) {
        UsageData d = {};
        d.session_pct = 7;
        const char* err = nullptr;
        TEST_ASSERT_FALSE_MESSAGE(wifi_payload_parse(json, &d, nullptr, 0, &err), json);
        TEST_ASSERT_NOT_NULL(err);
        TEST_ASSERT_EQUAL_FLOAT(7, d.session_pct);   // untouched
    }
}

static void test_zero_is_a_reading(void) {
    UsageData d;
    TEST_ASSERT_TRUE(parse("{\"session_pct\":0,\"weekly_pct\":0.0,\"session_reset_min\":0}", &d));
    TEST_ASSERT_EQUAL_FLOAT(0, d.session_pct);
    TEST_ASSERT_EQUAL_INT(0, d.session_reset_mins);
}

static void test_reset_times(void) {
    UsageData d;
    TEST_ASSERT_TRUE(parse("{\"session_pct\":1,\"weekly_pct\":2}", &d));
    TEST_ASSERT_EQUAL_INT(-1, d.session_reset_mins);
    TEST_ASSERT_EQUAL_INT(-1, d.weekly_reset_mins);
    TEST_ASSERT_TRUE(parse("{\"session_pct\":1,\"weekly_pct\":2,\"session_reset_min\":null,\"weekly_reset_hours\":-3}", &d));
    TEST_ASSERT_EQUAL_INT(-1, d.session_reset_mins);
    TEST_ASSERT_EQUAL_INT(-1, d.weekly_reset_mins);
    TEST_ASSERT_TRUE(parse("{\"session_pct\":1,\"weekly_pct\":2,\"session_reset_min\":94.6,\"weekly_reset_hours\":1.5}", &d));
    TEST_ASSERT_EQUAL_INT(95, d.session_reset_mins);
    TEST_ASSERT_EQUAL_INT(90, d.weekly_reset_mins);
    TEST_ASSERT_TRUE(parse("{\"session_pct\":1e30,\"weekly_pct\":2,\"weekly_reset_hours\":1e30}", &d));
    TEST_ASSERT_EQUAL_FLOAT(999, d.session_pct);
    TEST_ASSERT_EQUAL_INT(60 * 24 * 60, d.weekly_reset_mins);
}

static void test_updated_is_optional_and_cut(void) {
    UsageData d;
    char updated[8] = "old";
    TEST_ASSERT_TRUE(wifi_payload_parse("{\"session_pct\":1,\"weekly_pct\":2}", &d, updated, sizeof(updated), nullptr));
    TEST_ASSERT_EQUAL_STRING("", updated);
    TEST_ASSERT_TRUE(wifi_payload_parse("{\"session_pct\":1,\"weekly_pct\":2,\"updated\":\"2026-01-31T12:00:00Z\"}",
                                        &d, updated, sizeof(updated), nullptr));
    TEST_ASSERT_EQUAL_STRING("2026-01", updated);
}

// A sample shown a while after its fetch: the resets have come nearer.
static void test_age(void) {
    UsageData d;
    TEST_ASSERT_TRUE(parse("{\"session_pct\":1,\"weekly_pct\":2,\"session_reset_min\":95,\"weekly_reset_hours\":51}", &d));
    TEST_ASSERT_EQUAL_UINT32(0, d.age_ms);
    wifi_payload_age(&d, 20000);
    TEST_ASSERT_EQUAL_UINT32(20000, d.age_ms);
    TEST_ASSERT_EQUAL_INT(95, d.session_reset_mins);
    wifi_payload_age(&d, 85000);
    TEST_ASSERT_EQUAL_UINT32(85000, d.age_ms);
    TEST_ASSERT_EQUAL_INT(94, d.session_reset_mins);
    TEST_ASSERT_EQUAL_INT(51 * 60 - 1, d.weekly_reset_mins);
    d.session_reset_mins = 0;      // due: not below 0, which would read as "Not started"
    d.weekly_reset_mins = -1;      // unknown stays unknown
    wifi_payload_age(&d, 85000);
    TEST_ASSERT_EQUAL_INT(0, d.session_reset_mins);
    TEST_ASSERT_EQUAL_INT(-1, d.weekly_reset_mins);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_full_payload);
    RUN_TEST(test_other_fields_absent);
    RUN_TEST(test_no_data_is_not_zero);
    RUN_TEST(test_zero_is_a_reading);
    RUN_TEST(test_reset_times);
    RUN_TEST(test_updated_is_optional_and_cut);
    RUN_TEST(test_age);
    return UNITY_END();
}
