/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Modem speaker recordings: which WAV plays for which sound, the
 *          handshake's length from its recording, and the sounds made in
 *          code when a file is missing or the region isn't North America.
 *          The WAVs are made up by the test and read by the real
 *          sound_load_wav from a temporary asset folder.
 */
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include <gtest/gtest.h>

extern "C" {
#include <86box/modem/modem_sound.h>

int sound_sample_rate = 48000;
static void (*sound_callback)(int32_t *, uint16_t, void *);
static void *sound_callback_priv;
static int   asset_opens;
static std::string *asset_dir;

void *
sound_source_add_stream(uint8_t, void (*get_buffer)(int32_t *, uint16_t, void *), void *priv)
{
    sound_callback      = get_buffer;
    sound_callback_priv = priv;
    return priv;
}

void
sound_source_remove(void *)
{
}

/* sound_load_wav's only way to the files: "assets/..." names resolve in asset_dir. */
FILE *
asset_fopen(const char *fn, char *mode)
{
    asset_opens++;
    if (!asset_dir || strncmp(fn, "assets/", 7) != 0)
        return nullptr;
    return fopen((*asset_dir + "/" + (fn + 7)).c_str(), mode);
}
}

namespace {

constexpr int RATE = 48000;
constexpr double GAIN_ATL2 = 11000.0 * 0.55; /* 6050, after ATZ */
constexpr int NOISE = 61;                    /* the 1 % noise added at ATL2 while the speaker sounds */

/* Frame counts of sound.md §6.4.4's handshakes as cdtool writes them. */
const std::map<int, uint32_t> handshake_frames = {
    { MODEM_SOUND_STD_V21, 173544 }, { MODEM_SOUND_STD_V22, 106636 },
    { MODEM_SOUND_STD_V22BIS, 252729 }, { MODEM_SOUND_STD_V32, 293233 },
    { MODEM_SOUND_STD_V32BIS, 266942 }, { MODEM_SOUND_STD_V34, 392126 },
    { MODEM_SOUND_STD_K56FLEX, 752618 }
};
const char *const handshake_names[] = { "v21", "v22", "v22bis", "v32", "v32bis", "v34", "v90" };

/* The pin's plans (hs_plan_build), what a missing file or another region gives. */
const std::map<int, uint32_t> plan_ms = {
    { MODEM_SOUND_STD_V21, 4200 }, { MODEM_SOUND_STD_V22, 6175 }, { MODEM_SOUND_STD_V22BIS, 6675 },
    { MODEM_SOUND_STD_V32, 9000 }, { MODEM_SOUND_STD_V32BIS, 10500 }, { MODEM_SOUND_STD_V34, 15060 },
    { MODEM_SOUND_STD_K56FLEX, 16760 }
};

/* Left out, so their sounds stay made in code. */
const char *const missing[] = { "dtmf/d.wav", "handshake/v22.wav" };

int16_t
handshake_value(uint32_t i)
{
    /* A 300 Hz-ish triangle, so a lag or a wrong file shows. */
    const int p = static_cast<int>(i % 160);
    return static_cast<int16_t>((p < 80 ? p : 160 - p) * 300 - 12000);
}

int16_t
dtmf_value(int k)
{
    return static_cast<int16_t>(1000 * (k + 1));
}

void
write_wav(const std::string &path, const std::vector<int16_t> &v)
{
    FILE *f = fopen(path.c_str(), "wb");
    ASSERT_NE(f, nullptr) << path;
    const uint32_t data = static_cast<uint32_t>(v.size() * 2);
    const uint32_t riff = 36 + data, fmt = 16, rate = RATE, byte_rate = RATE * 2;
    const uint16_t pcm = 1, ch = 1, align = 2, bits = 16;
    fwrite("RIFF", 1, 4, f);
    fwrite(&riff, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmt, 4, 1, f);
    fwrite(&pcm, 2, 1, f);
    fwrite(&ch, 2, 1, f);
    fwrite(&rate, 4, 1, f);
    fwrite(&byte_rate, 4, 1, f);
    fwrite(&align, 2, 1, f);
    fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&data, 4, 1, f);
    fwrite(v.data(), 2, v.size(), f);
    fclose(f);
}

/* Writes the asset folder once, before the first modem_sound_init reads it. */
void
make_assets()
{
    if (asset_dir)
        return;
    char tmpl[] = "/tmp/modem_rec_XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    asset_dir = new std::string(tmpl);
    const std::string dir = *asset_dir + "/sounds/modem";
    for (const char *sub : { "/sounds", "/sounds/modem", "/sounds/modem/dtmf", "/sounds/modem/handshake" })
        mkdir((*asset_dir + sub).c_str(), 0755);

    auto skip = [](const std::string &name) {
        for (const char *m : missing)
            if (name == m)
                return true;
        return false;
    };
    auto put = [&](const std::string &name, const std::vector<int16_t> &v) {
        if (!skip(name))
            write_wav(dir + "/" + name, v);
    };

    /* Dial tone: 1 s, first half 8000, second half -8000 (a loop shows as a repeat). */
    std::vector<int16_t> dial(RATE);
    for (size_t i = 0; i < dial.size(); i++)
        dial[i] = i < dial.size() / 2 ? 8000 : -8000;
    put("dial.wav", dial);
    /* Ringback and busy: 0.1 s each, so 3 s of either loops. */
    put("ringback.wav", std::vector<int16_t>(RATE / 10, 20000));
    std::vector<int16_t> busy(RATE / 10);
    for (size_t i = 0; i < busy.size(); i++)
        busy[i] = i < busy.size() / 2 ? -20000 : 20000;
    put("busy.wav", busy);
    put("ring.wav", std::vector<int16_t>(21600, 10000)); /* 0.45 s */
    const char *dtmf[] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
                           "a", "b", "c", "d", "star", "pound" };
    for (int k = 0; k < 16; k++)
        put(std::string("dtmf/") + dtmf[k] + ".wav", std::vector<int16_t>(RATE, dtmf_value(k)));
    int n = 0;
    for (const auto &hs : handshake_frames) {
        std::vector<int16_t> v(hs.second);
        for (uint32_t i = 0; i < v.size(); i++)
            v[i] = handshake_value(i);
        put(std::string("handshake/") + handshake_names[n++] + ".wav", v);
    }
}

std::vector<int32_t>
render(uint32_t samples)
{
    std::vector<int32_t> left;
    left.reserve(samples);
    while (samples) {
        const auto count = static_cast<uint16_t>(std::min(samples, 32000u));
        std::vector<int32_t> buffer(static_cast<size_t>(count) * 2);
        sound_callback(buffer.data(), count, sound_callback_priv);
        for (uint16_t i = 0; i < count; i++) {
            EXPECT_EQ(buffer[i * 2], buffer[i * 2 + 1]);
            left.push_back(buffer[i * 2]);
        }
        samples -= count;
    }
    return left;
}

std::vector<int32_t>
render_ms(uint32_t ms)
{
    return render(ms * RATE / 1000);
}

/* What the speaker gives for a recording's value v at a factor, before the noise. */
int32_t
expected(int16_t v, double factor, double gain = GAIN_ATL2)
{
    return static_cast<int32_t>(factor * v / 32768.0 * gain);
}

/* Every sample of out[from, to) is want(i) within the noise. */
template <typename F>
void
expect_near(const std::vector<int32_t> &out, size_t from, size_t to, F want, const char *what,
            int noise = NOISE)
{
    ASSERT_LE(to, out.size()) << what;
    size_t bad = 0, first = 0;
    for (size_t i = from; i < to; i++)
        if (std::abs(out[i] - want(i)) > noise && !bad++)
            first = i;
    EXPECT_EQ(bad, 0u) << what << ": first at " << first << " got " << out[first] << " want " << want(first);
}

/* Mean magnitude: the recording's handshake triangle averages about 830 at ATL2, the plan's
   600 ms of line noise before its answer tone far less. */
double
mean_abs(const std::vector<int32_t> &out, size_t from, size_t to)
{
    double sum = 0.0;
    for (size_t i = from; i < to; i++)
        sum += std::abs(out[i]);
    return sum / static_cast<double>(to - from);
}

void
expect_silent(const std::vector<int32_t> &out, size_t from, size_t to, const char *what)
{
    expect_near(out, from, to, [](size_t) { return 0; }, what);
}

class ModemSoundRecordings : public ::testing::Test {
protected:
    modem_sound_t *sound = nullptr;

    void SetUp() override
    {
        make_assets();
        sound = modem_sound_init();
        ASSERT_NE(sound, nullptr);
        ASSERT_NE(sound_callback, nullptr);
        modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_FULL, MODEM_SOUND_STD_AUTO);
        modem_sound_speaker(sound, 1, 2); /* ATZ: ATM1 ATL2 */
    }

    void TearDown() override
    {
        modem_sound_close(sound);
    }
};

} // namespace

TEST_F(ModemSoundRecordings, LoadedOnceByTheFirstInit)
{
    const int opens = asset_opens;
    EXPECT_EQ(opens, 27); /* every name tried once, the two missing ones too */
    modem_sound_t *second = modem_sound_init();
    ASSERT_NE(second, nullptr);
    modem_sound_close(second);
    EXPECT_EQ(asset_opens, opens);
}

TEST_F(ModemSoundRecordings, HandshakeLengthIsTheRecordings)
{
    for (int standard = MODEM_SOUND_STD_V21; standard < MODEM_SOUND_STD_COUNT; standard++) {
        SCOPED_TRACE(standard);
        const int key = std::min(standard, static_cast<int>(MODEM_SOUND_STD_K56FLEX));
        modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_FULL, standard);
        const uint32_t want = key == MODEM_SOUND_STD_V22 ? plan_ms.at(key) /* missing: the plan */
                                                         : handshake_frames.at(key) * 1000u / RATE;
        EXPECT_EQ(modem_sound_handshake_for(sound, 2400), want);
        EXPECT_EQ(modem_sound_connect_for(sound, 2400), want > 12000 ? want - 6000 : want / 2);
    }

    /* Automatic: from the DTE rate, as the pin picks the standard. */
    modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_FULL, MODEM_SOUND_STD_AUTO);
    EXPECT_EQ(modem_sound_handshake_for(sound, 14400), 5561u);
    EXPECT_EQ(modem_sound_handshake_for(sound, 28800), 8169u);
    EXPECT_EQ(modem_sound_handshake_for(sound, 57600), 15679u);
    EXPECT_EQ(modem_sound_handshake_for(sound, 300), 3615u);

    /* The simple and off handshakes don't use recordings. */
    modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_SIMPLE, MODEM_SOUND_STD_V32BIS);
    EXPECT_EQ(modem_sound_handshake_for(sound, 14400), modem_sound_handshake_ms());
    modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_OFF, MODEM_SOUND_STD_V32BIS);
    EXPECT_EQ(modem_sound_handshake_for(sound, 14400), 0u);
}

TEST_F(ModemSoundRecordings, OtherRegionsKeepThePlanCheckedWhenUsed)
{
    /* The region is set after modem_sound_init, so it counts when the sound plays. */
    modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_FULL, MODEM_SOUND_STD_V32BIS);
    for (int region = MODEM_SOUND_REGION_UK; region < MODEM_SOUND_REGION_COUNT; region++) {
        SCOPED_TRACE(region);
        modem_sound_set_region(sound, region);
        EXPECT_EQ(modem_sound_handshake_for(sound, 14400), 10500u);
    }
    modem_sound_set_region(sound, MODEM_SOUND_REGION_NORTH_AMERICA);
    EXPECT_EQ(modem_sound_handshake_for(sound, 14400), 5561u);
}

TEST_F(ModemSoundRecordings, AnsweringPlaysTheHandshakeRecordingToItsEnd)
{
    const uint32_t frames = handshake_frames.at(MODEM_SOUND_STD_V32BIS);
    const uint32_t end    = 5561u * RATE / 1000u; /* the phase ends at the whole ms */
    for (int mode = 1; mode <= 3; mode++) {
        SCOPED_TRACE(mode);
        modem_sound_speaker(sound, mode, 2);
        modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_FULL, MODEM_SOUND_STD_V32BIS);
        modem_sound_event(sound, MODEM_SOUND_ANSWER, nullptr, MODEM_SOUND_ANSWER_ARG(1, 14400));
        auto out = render(end - 1);
        modem_sound_event(sound, MODEM_SOUND_CONNECT, nullptr, 0);
        auto rest = render(RATE);
        out.insert(out.end(), rest.begin(), rest.end());
        expect_near(out, 0, end - 1, [](size_t i) { return expected(handshake_value(i), 0.75); },
                    "handshake");
        ASSERT_LT(end, frames);
        expect_silent(out, end + 1, out.size(), "after CONNECT");
        EXPECT_EQ(*std::max_element(out.begin() + end + 1, out.end()), 0); /* no noise either */
    }

    /* ATM3 on the modem that dials: silent. ATM0: silent. */
    for (const int answerer : { 0, 1 }) {
        modem_sound_speaker(sound, answerer ? 0 : 3, 2);
        modem_sound_event(sound, MODEM_SOUND_ANSWER, nullptr, MODEM_SOUND_ANSWER_ARG(answerer, 14400));
        auto out = render_ms(1000);
        EXPECT_EQ(*std::max_element(out.begin(), out.end()), 0);
        EXPECT_EQ(*std::min_element(out.begin(), out.end()), 0);
        modem_sound_event(sound, MODEM_SOUND_HANGUP, nullptr, 0);
    }

    /* ATL3 scales it as the pin's level does. */
    modem_sound_speaker(sound, 2, 3);
    modem_sound_event(sound, MODEM_SOUND_ANSWER, nullptr, MODEM_SOUND_ANSWER_ARG(1, 14400));
    auto out = render_ms(100);
    expect_near(out, 0, out.size(),
                [](size_t i) { return expected(handshake_value(i), 0.75, 11000.0 * 0.85); }, "ATL3", 95);
    modem_sound_event(sound, MODEM_SOUND_HANGUP, nullptr, 0);
}

TEST_F(ModemSoundRecordings, MissingHandshakeFileKeepsThePlan)
{
    modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_FULL, MODEM_SOUND_STD_V22);
    modem_sound_event(sound, MODEM_SOUND_ANSWER, nullptr, MODEM_SOUND_ANSWER_ARG(1, 1200));
    /* The pin's V.22 plan starts with 600 ms of silence (noise only), then the answer tone. */
    auto out = render_ms(1500);
    EXPECT_LT(mean_abs(out, 0, RATE / 2), 300.0) << "plan's first 600 ms, not the recording";
    EXPECT_GT(*std::max_element(out.begin() + RATE, out.end()), 1000);
    modem_sound_event(sound, MODEM_SOUND_HANGUP, nullptr, 0);
}

TEST_F(ModemSoundRecordings, OtherRegionPlaysThePlanNotTheRecording)
{
    modem_sound_set_region(sound, MODEM_SOUND_REGION_EUROPE);
    modem_sound_set_handshake(sound, MODEM_SOUND_HANDSHAKE_FULL, MODEM_SOUND_STD_V32BIS);
    modem_sound_event(sound, MODEM_SOUND_ANSWER, nullptr, MODEM_SOUND_ANSWER_ARG(1, 14400));
    auto out = render_ms(500);
    EXPECT_LT(mean_abs(out, 0, out.size()), 300.0) << "plan's first 600 ms, not the recording";
    modem_sound_event(sound, MODEM_SOUND_HANGUP, nullptr, 0);
    modem_sound_set_region(sound, MODEM_SOUND_REGION_NORTH_AMERICA);
}

TEST_F(ModemSoundRecordings, RingPlaysAtTheStartOfEachCycle)
{
    modem_sound_event(sound, MODEM_SOUND_RINGING, nullptr, 0);
    auto out = render_ms(12600);
    const int32_t ring = expected(10000, 0.6);
    for (const uint32_t start : { 0u, 6000u, 12000u }) {
        SCOPED_TRACE(start);
        const size_t s = start * RATE / 1000;
        expect_near(out, s, s + 21600, [&](size_t) { return ring; }, "ring");
        expect_silent(out, s + 21600, s + RATE / 2, "after the ring");
    }
    expect_silent(out, RATE, 6 * RATE, "between rings");
    modem_sound_event(sound, MODEM_SOUND_HANGUP, nullptr, 0);
}

TEST_F(ModemSoundRecordings, DialToneDigitsRingbackAndBusy)
{
    /* Detect on: 800 ms of dial tone; S11 50: each digit 50 ms on, 50 off; then 600 ms. */
    modem_sound_event(sound, MODEM_SOUND_DIAL, "1#D", MODEM_SOUND_DIAL_ARG(2, 2, 50, 0, 1));
    auto out = render_ms(800 + 300 + 600);
    const size_t ms = RATE / 1000;
    expect_near(out, 0, 800 * ms, [](size_t i) {
        return expected((i % RATE) < RATE / 2 ? 8000 : -8000, 1.0);
    }, "dial tone");
    expect_near(out, 800 * ms, 850 * ms, [](size_t) { return expected(dtmf_value(1), 1.0); }, "digit 1");
    expect_silent(out, 850 * ms, 900 * ms, "gap");
    expect_near(out, 900 * ms, 950 * ms, [](size_t) { return expected(dtmf_value(15), 1.0); }, "#");
    /* D's file is missing: the pin's 941 + 1633 Hz pair, so it changes sign. */
    const auto d = std::minmax_element(out.begin() + 1000 * ms, out.begin() + 1050 * ms);
    EXPECT_LT(*d.first, -1000);
    EXPECT_GT(*d.second, 1000);
    expect_silent(out, 1050 * ms, 1700 * ms, "after the digits");

    /* Ringback follows the dial, looped from its start (the dial's last step ends a sample in). */
    out = render_ms(1000);
    expect_near(out, 1, out.size(), [](size_t) { return expected(20000, 0.6); }, "ringback");
    modem_sound_event(sound, MODEM_SOUND_HANGUP, nullptr, 0);

    /* Busy: looped for 3 s, then nothing. */
    modem_sound_event(sound, MODEM_SOUND_BUSY, nullptr, 0);
    out = render_ms(3500);
    expect_near(out, 0, 3000 * ms, [](size_t i) {
        return expected((i % (RATE / 10)) < RATE / 20 ? -20000 : 20000, 0.6);
    }, "busy");
    expect_silent(out, 3000 * ms + 1, out.size(), "after busy");
}

TEST_F(ModemSoundRecordings, OtherRegionDialsInCode)
{
    modem_sound_set_region(sound, MODEM_SOUND_REGION_UK);
    modem_sound_event(sound, MODEM_SOUND_DIAL, "", MODEM_SOUND_DIAL_ARG(2, 2, 50, 0, 1));
    auto out = render_ms(700);
    /* The code's 350 + 440 Hz pair swings both ways; the recording here is 8000 for 0.5 s. */
    const auto mm = std::minmax_element(out.begin(), out.begin() + RATE / 2);
    EXPECT_LT(*mm.first, -1000);
    EXPECT_GT(*mm.second, 1000);
    modem_sound_event(sound, MODEM_SOUND_HANGUP, nullptr, 0);
    modem_sound_set_region(sound, MODEM_SOUND_REGION_NORTH_AMERICA);
}
