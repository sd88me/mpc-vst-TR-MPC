/* l808_knobs — 8X8's knobs, checked on the board itself (l808_board.h), lane by lane, with the knobs set as the
 * engine sets them (sc808_engine.cpp, l808_knobs) and accented hits:
 *   - every Decay rings longer when it is turned up (-40 dB length at 0 < default < 127);
 *   - every Tune changes the sound;
 *   - nothing is still ringing 8 s after a hit, at any end of Tune and Decay, or after a roll at full Decay.
 * Exits non-zero on a failure. From the repo root:
 *
 *   g++ -std=gnu++17 -O3 -DLEMUS_TOL=1e-3 -DLEMUS_LINTOL=1e-3 -DLEMUS_GROUP_OVER=1 -pthread \
 *     -Iports/common -Iports/8w8/src/dsp -Iports/8w8/src/vendor/lemus -Iports/8w8/src/vendor/lemus/generated \
 *     ports/8w8/src/tools/l808_knobs.cpp ports/8w8/src/dsp/l808_board.cpp \
 *     ports/8w8/src/vendor/lemus/tr808/core/{circuit,voiceboard,parallel,oversampler,trimmers,machine,ucom43,factory}.cpp \
 *     -o /tmp/l808_knobs && L808_WORKERS=0 /tmp/l808_knobs
 *
 * AGPL-3.0 (with Lemus).
 */
#include "l808_board.h"
#include "sc808_params.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

const int kRate = 44100, kBlock = 128;
const char *const kIds[l808::kLanes] = {"bd", "sd", "lt", "mt", "ht", "lc", "mc", "hc",
                                        "rs", "cl", "ma", "cp", "cb", "ch", "oh", "cy"};

const sc808_pot_t *pot(int lane, const char *knob)
{
    const std::string key = std::string(kIds[lane]) + "_" + knob;
    for (const auto &p : g_sc808_pots)
        if (key == p.key) return &p;
    return nullptr;
}

float potValue(const sc808_pot_t &p, int at)
{
    const float t = float(at) / 127.0f;
    if (p.curve == SC808_EXP && p.min > 0.0f) return p.min * std::pow(p.max / p.min, t);
    return p.min + (p.max - p.min) * t;
}

/* The knobs of every lane at their defaults, but `lane`'s Tune and Decay pots (-1: default). */
void knobsFor(int lane, int tuneAt, int decayAt, l808::LaneKnobs (&k)[l808::kLanes])
{
    const sc808_pot_t &bdTone = *pot(0, "tone"), &snappy = *pot(1, "snappy");
    for (int l = 0; l < l808::kLanes; ++l) {
        const sc808_pot_t *t = pot(l, "tune"), *d = pot(l, "decay");
        const int tp = t ? (l == lane && tuneAt >= 0 ? tuneAt : t->def) : 64;
        const int dp = d ? (l == lane && decayAt >= 0 ? decayAt : d->def) : 64;
        if (t) {
            const float tune = potValue(*t, tp), tdef = potValue(*t, t->def);
            k[l].ratio = l >= 12 ? tune / tdef : std::pow(2.0f, (tune - tdef) / 12.0f);
        }
        k[l].tunePot = float(tp) / 127.0f;
        k[l].decay = float(dp) / 127.0f;
        k[l].decayDef = float(d ? d->def : 64) / 127.0f;
        k[l].tone = float(bdTone.def) / 127.0f;
        k[l].snappy = float(snappy.def) / 127.0f;
    }
}

struct Hit {
    std::vector<float> out;
    float peak = 0, tail = 0;
    double length = 0; /* s, to the last sample within 40 dB of the peak */
};

/* hits: 1, or a roll of that many, one every 60 ms. */
Hit render(int lane, int tuneAt, int decayAt, int hits = 1)
{
    l808::LaneKnobs k[l808::kLanes];
    knobsFor(lane, tuneAt, decayAt, k);
    l808::Engine e(kRate, k);
    e.setLatency(0);
    float buf[l808::kLanes][kBlock];
    float *lanes[l808::kLanes];
    for (int l = 0; l < l808::kLanes; ++l) lanes[l] = buf[l];
    const int every = kRate * 6 / 100 / kBlock;
    Hit h;
    for (int i = 0; i < 8 * kRate / kBlock; ++i) {
        if (i % every == 0 && i / every < hits) e.trigger(lane, 1.0f);
        e.render(kBlock, lanes);
        h.out.insert(h.out.end(), buf[lane], buf[lane] + kBlock);
    }
    for (float x : h.out) h.peak = std::max(h.peak, std::fabs(x));
    for (size_t i = 0; i < h.out.size(); ++i)
        if (std::fabs(h.out[i]) > 0.01f * h.peak) h.length = double(i) / kRate;
    for (size_t i = h.out.size() - kRate / 2; i < h.out.size(); ++i) h.tail = std::max(h.tail, std::fabs(h.out[i]));
    return h;
}

/* How far apart two hits are, as a share of their energy. */
double differ(const Hit &a, const Hit &b)
{
    double d = 0, e = 0;
    for (size_t i = 0; i < a.out.size(); ++i) {
        d += double(a.out[i] - b.out[i]) * (a.out[i] - b.out[i]);
        e += double(a.out[i]) * a.out[i] + double(b.out[i]) * b.out[i];
    }
    return e > 0 ? d / e : 0;
}

std::string check(int lane, int &fails)
{
    std::string report;
    char line[200];
    auto say = [&](bool ok, const char *what) {
        if (!ok) ++fails;
        std::snprintf(line, sizeof line, "%-4s %-2s %s\n", ok ? "ok" : "FAIL", kIds[lane], what);
        report += line;
    };
    char what[160];
    const bool hasTune = pot(lane, "tune") != nullptr;
    /* SD's "decay" pot is the hardware's TONE, not a length */
    const bool hasDecay = pot(lane, "decay") != nullptr && std::strcmp(kIds[lane], "sd") != 0;

    const Hit def = render(lane, -1, -1);
    std::snprintf(what, sizeof what, "plays (peak %.3f)", def.peak);
    say(def.peak > 0.01f, what);
    if (hasDecay) {
        const Hit lo = render(lane, -1, 0), hi = render(lane, -1, 127);
        std::snprintf(what, sizeof what, "Decay up is longer: %.3f s < %.3f s < %.3f s", lo.length, def.length, hi.length);
        say(lo.length < def.length && def.length < hi.length, what);
    }
    /* OH and CY have no Tune of their own on the metal source: CH's moves it (l808_board.h) */
    if (hasTune && lane != 14 && lane != 15) {
        const Hit lo = render(lane, 0, -1), hi = render(lane, 127, -1);
        std::snprintf(what, sizeof what, "Tune changes the sound (0 vs 127: %.2f)", differ(lo, hi));
        say(differ(lo, hi) > 0.01, what);
    }
    const int tunes[3] = {0, -1, 127}, decays[3] = {0, -1, 127};
    float worst = 0;
    int wt = -1, wd = -1;
    for (int t : tunes)
        for (int d : decays) {
            const Hit h = render(lane, hasTune ? t : -1, pot(lane, "decay") ? d : -1);
            if (h.tail > worst) worst = h.tail, wt = t, wd = d;
        }
    std::snprintf(what, sizeof what, "quiet 8 s after a hit (worst %.4f, tune %d decay %d)", worst, wt, wd);
    say(worst < 1e-3f, what);
    if (hasDecay) {
        const Hit roll = render(lane, -1, 127, 32);
        std::snprintf(what, sizeof what, "quiet after a roll of 32 at full Decay (%.4f)", roll.tail);
        say(roll.tail < 1e-3f, what);
    }
    return report;
}

} // namespace

int main()
{
    std::string reports[l808::kLanes];
    int fails[l808::kLanes] = {};
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
        pool.emplace_back([&] {
            for (int l; (l = next++) < l808::kLanes;) reports[l] = check(l, fails[l]);
        });
    for (auto &t : pool) t.join();
    int total = 0;
    for (int l = 0; l < l808::kLanes; ++l) {
        std::fputs(reports[l].c_str(), stdout);
        total += fails[l];
    }
    std::printf("%d failure(s)\n", total);
    return total ? 1 : 0;
}
