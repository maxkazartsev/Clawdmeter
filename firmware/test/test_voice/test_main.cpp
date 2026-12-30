#include <unity.h>
#include <math.h>
#include <string>
#include <vector>
#include <string.h>
#include "../../src/voice_audio.h"
#include "../../src/voice_model.h"

void setUp(void) {}
void tearDown(void) {}

static std::vector<int16_t> tone(double hz, double amp, size_t n) {
    std::vector<int16_t> v(n);
    for (size_t i = 0; i < n; i++) v[i] = (int16_t)lround(amp * sin(2 * M_PI * hz * i / 44100.0));
    return v;
}

static std::vector<int16_t> resample(const std::vector<int16_t>& in, size_t block) {
    static int16_t coeff[RESAMPLE_COEFF_COUNT];
    resample_table(coeff);
    Resampler r;
    resample_reset(&r, coeff);
    std::vector<int16_t> out(in.size());
    size_t made = 0;
    for (size_t i = 0; i < in.size(); i += block) {
        const size_t k = in.size() - i < block ? in.size() - i : block;
        made += resample_feed(&r, &in[i], k, &out[made], out.size() - made);
    }
    out.resize(made);
    return out;
}

static double rms(const std::vector<int16_t>& v, size_t from) {
    double s = 0;
    for (size_t i = from; i < v.size(); i++) s += (double)v[i] * v[i];
    return sqrt(s / (v.size() - from));
}

static void test_one_second_in_one_second_out(void) {
    TEST_ASSERT_INT_WITHIN(1, 16000, (int)resample(tone(440, 8000, 44100), 441).size());
}

static void test_speech_band_passes_as_the_same_tone(void) {
    for (double hz : { 200.0, 1000.0, 3000.0, 5500.0 }) {
        const auto out = resample(tone(hz, 10000, 44100), 441);
        // Against an ideal tone at 16 kHz, delayed by the filter's half length.
        double err = 0;
        for (size_t i = 200; i < out.size(); i++) {
            const double t = i / 16000.0 - (RESAMPLE_TAPS / 2) / 44100.0;
            const double d = out[i] - 10000 * sin(2 * M_PI * hz * t);
            err += d * d;
        }
        TEST_ASSERT_TRUE_MESSAGE(sqrt(err / (out.size() - 200)) < 150, "tone distorted");
    }
}

static void test_above_the_output_band_is_removed(void) {
    for (double hz : { 10000.0, 14000.0, 20000.0 })
        TEST_ASSERT_TRUE_MESSAGE(rms(resample(tone(hz, 10000, 44100), 441), 200) < 100, "folds back");
}

static void test_blocks_do_not_matter(void) {
    const auto in = tone(700, 12000, 9000);
    TEST_ASSERT_TRUE(resample(in, 441) == resample(in, 37));
}

static void test_full_scale_does_not_wrap(void) {
    std::vector<int16_t> square(4410);
    for (size_t i = 0; i < square.size(); i++) square[i] = (i / 60) & 1 ? 32767 : -32768;
    const auto out = resample(square, 441);
    for (size_t i = 60; i < out.size(); i++) {
        const size_t mid = (size_t)lround(i * 441.0 / 160 - RESAMPLE_TAPS / 2);
        if (mid % 60 > 15 && mid % 60 < 45) TEST_ASSERT_TRUE((out[i] > 0) == (square[mid] > 0));
    }
}

static void test_capacity_is_kept(void) {
    static int16_t coeff[RESAMPLE_COEFF_COUNT];
    resample_table(coeff);
    Resampler r;
    resample_reset(&r, coeff);
    int16_t out[11];
    out[10] = 1234;
    const auto in = tone(500, 5000, 441);
    TEST_ASSERT_EQUAL(10, resample_feed(&r, in.data(), in.size(), out, 10));
    TEST_ASSERT_EQUAL(1234, out[10]);
}

// The same pulse is decoded in tools/usage_server/test_voice.py: change both.
static void test_adpcm_bytes(void) {
    const int16_t pcm[] = { 0, 40, 120, 300, 700, 1500, 3000, 2000, -500, -4000, -12000, -32768, 32767, 20000, 5000, 5 };
    uint8_t out[8];
    TEST_ASSERT_EQUAL(8, adpcm_encode(pcm, 16, out));
    const uint8_t want[] = { 0x70, 0x77, 0x77, 0x47, 0xFF, 0xFF, 0x17, 0x8A };
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, 8);
    TEST_ASSERT_EQUAL(1, adpcm_encode(pcm, 3, out));
}

static void test_adpcm_in_place(void) {
    auto pcm = tone(700, 9000, 4000);
    std::vector<uint8_t> apart(2000);
    adpcm_encode(pcm.data(), pcm.size(), apart.data());
    adpcm_encode(pcm.data(), pcm.size(), (uint8_t*)pcm.data());
    TEST_ASSERT_EQUAL_MEMORY(apart.data(), pcm.data(), 2000);
}

static void test_adpcm_round_trip_in_pieces(void) {
    const auto pcm = tone(700, 9000, 4000);
    uint8_t packed[2000];
    adpcm_encode(pcm.data(), pcm.size(), packed);
    std::vector<int16_t> back(4000);
    AdpcmDecoder d = {};
    for (size_t at = 0; at < 2000; at += 100) adpcm_decode(&d, packed + at, 100, &back[2 * at]);
    double err = 0;
    for (size_t i = 100; i < 4000; i++) err += pow(back[i] - pcm[i], 2);
    TEST_ASSERT_TRUE(sqrt(err / 3900) < 300);
}

static void test_doubling_keeps_the_tone(void) {
    // tone() counts at 44.1 kHz: 2 kHz there is 1 kHz at half the rate.
    const auto want = tone(1000, 10000, 2000), in = tone(2000, 10000, 1000);
    std::vector<int16_t> out(2000);
    Doubler d = {};
    double_rate(&d, in.data(), 300, out.data());
    double_rate(&d, in.data() + 300, 700, out.data() + 600);
    for (size_t i = 10; i < 2000; i++) TEST_ASSERT_INT_WITHIN(60, want[i - 4], out[i]);
}

static void test_level(void) {
    const std::vector<int16_t> silence(800, 0);
    TEST_ASSERT_EQUAL(0, voice_level(silence.data(), silence.size()));
    TEST_ASSERT_EQUAL(0, voice_level(silence.data(), 0));
    const auto quiet = tone(500, 300, 800), loud = tone(500, 30000, 800);
    TEST_ASSERT_INT_WITHIN(5, 32, voice_level(quiet.data(), quiet.size()));
    TEST_ASSERT_EQUAL(100, voice_level(loud.data(), loud.size()));
}

static void test_reply_lines(void) {
    char t[64];
    uint32_t n = 7;
    TEST_ASSERT_EQUAL(VOICE_LINE_HEARD, voice_line_parse("{\"heard\": \"Привет\"}", t, sizeof(t), &n));
    TEST_ASSERT_EQUAL_STRING("Привет", t);
    TEST_ASSERT_EQUAL(VOICE_LINE_ANSWER, voice_line_parse("{\"answer\":\"a\\nb\"}", t, sizeof(t), &n));
    TEST_ASSERT_EQUAL_STRING("a\nb", t);
    TEST_ASSERT_EQUAL(VOICE_LINE_ERROR, voice_line_parse("{\"error\":\"no\"}", t, sizeof(t), &n));
    TEST_ASSERT_EQUAL(VOICE_LINE_DONE, voice_line_parse("{\"done\":true}", t, sizeof(t), &n));
    TEST_ASSERT_EQUAL(7, n);
    TEST_ASSERT_EQUAL(VOICE_LINE_SPEECH, voice_line_parse("{\"speech\": 41000}", t, sizeof(t), &n));
    TEST_ASSERT_EQUAL(41000, n);
    strcpy(t, "kept");
    for (const char* bad : { "", " ", "{", "[]", "{\"answer\":5}", "<html>" })
        TEST_ASSERT_EQUAL(VOICE_LINE_NONE, voice_line_parse(bad, t, sizeof(t), &n));
    TEST_ASSERT_EQUAL_STRING("kept", t);
}

static void test_copy_keeps_whole_characters(void) {
    char t[6];
    voice_copy(t, sizeof(t), "абв");          // 6 bytes, 5 fit: two characters
    TEST_ASSERT_EQUAL_STRING("аб", t);
    voice_copy(t, sizeof(t), "abcde");
    TEST_ASSERT_EQUAL_STRING("abcde", t);
}

static void test_ask_url(void) {
    char u[64];
    TEST_ASSERT_TRUE(voice_ask_url("https://a.b/usage.json?key=x/y", u, sizeof(u)));
    TEST_ASSERT_EQUAL_STRING("https://a.b/ask?key=x/y", u);
    TEST_ASSERT_TRUE(voice_ask_url("http://a:8787/p/usage.json", u, sizeof(u)));
    TEST_ASSERT_EQUAL_STRING("http://a:8787/p/ask", u);
    TEST_ASSERT_TRUE(voice_ask_url("http://a", u, sizeof(u)));
    TEST_ASSERT_EQUAL_STRING("http://a/ask", u);
    TEST_ASSERT_FALSE(voice_ask_url("nonsense", u, sizeof(u)));
    TEST_ASSERT_FALSE(voice_ask_url("https://a.b/usage.json?key=x/y", u, 23));
}

static void test_url_split(void) {
    VoiceUrl u;
    TEST_ASSERT_TRUE(voice_url_split("https://a.b/ask?key=x:1", &u));
    TEST_ASSERT_TRUE(u.https);
    TEST_ASSERT_EQUAL_STRING("a.b", u.host);
    TEST_ASSERT_EQUAL(443, u.port);
    TEST_ASSERT_EQUAL_STRING("/ask?key=x:1", u.path);
    TEST_ASSERT_TRUE(voice_url_split("http://mac.local:8787/ask", &u));
    TEST_ASSERT_FALSE(u.https);
    TEST_ASSERT_EQUAL(8787, u.port);
    TEST_ASSERT_EQUAL_STRING("/ask", u.path);
    for (const char* bad : { "ftp://a/", "https:///x", "http://a:0/", "http://a:99999/" })
        TEST_ASSERT_FALSE(voice_url_split(bad, &u));
}

static void test_answer_time_follows_its_length(void) {
    TEST_ASSERT_EQUAL(20000 + 6 * 130, voice_answer_ms("Привет"));
    TEST_ASSERT_EQUAL(180000, voice_answer_ms(std::string(5000, 'a').c_str()));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_one_second_in_one_second_out);
    RUN_TEST(test_speech_band_passes_as_the_same_tone);
    RUN_TEST(test_above_the_output_band_is_removed);
    RUN_TEST(test_blocks_do_not_matter);
    RUN_TEST(test_full_scale_does_not_wrap);
    RUN_TEST(test_capacity_is_kept);
    RUN_TEST(test_adpcm_bytes);
    RUN_TEST(test_adpcm_in_place);
    RUN_TEST(test_level);
    RUN_TEST(test_adpcm_round_trip_in_pieces);
    RUN_TEST(test_doubling_keeps_the_tone);
    RUN_TEST(test_url_split);
    RUN_TEST(test_reply_lines);
    RUN_TEST(test_copy_keeps_whole_characters);
    RUN_TEST(test_ask_url);
    RUN_TEST(test_answer_time_follows_its_length);
    return UNITY_END();
}
