#pragma once
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>
#include "Keyframes.h"

/**
 * Show format V7: custom effects, layers, blends, parts with their own clocks and
 * lights that stay dark. Studio draws its preview from the same description, so
 * every rule here has a counterpart in render.ts and customEffect.ts.
 *
 * Nothing depends on the previous frame. Any time can be drawn directly, which is
 * what a remote cue or a late radio packet needs.
 *
 * Times and clocks are doubles and are worked out once per look and frame. Work
 * for each light uses integers, because the RP2040 has no floating point unit.
 *
 * No Arduino dependencies, so the same file is tested on a computer.
 */
namespace layered
{
constexpr uint16_t VERSION = 7;
constexpr uint32_t PREFIX = 16 + 224 * 8; // The V5 header and prop table come first, unchanged.
constexpr uint32_t MAX_BODY = 96 * 1024;
constexpr uint32_t CUE_BYTES = 32;
constexpr uint16_t NONE = 0xFFFF;
constexpr int MAX_STOPS = 16, MAX_CHAIN = 32;

// ------------------------------------------------------------ the file

struct Directory
{
    uint32_t bytes; // From here to the remote cues.
    uint32_t check; // FNV-1a over everything except this field and the cues.
    uint16_t tempos, clips, spans, layers, customs, darks, looks, stops, ranges, heightSets, keys, reserved;
    uint32_t heights;
    uint32_t reserved2;
};
struct Tempo
{
    double startMs, startBeat, msPerBeat, beatsPerMeasure;
};
// In priority order: top track first, and the later start first within a track.
struct Clip
{
    double start, end, blendMs;
    uint32_t mask[7];
    uint16_t lane;
    uint8_t blend, hold; // 0 cut, 1 crossfade, 2 through black
    uint16_t firstSpan, spans, firstLayer, layers;
};
// What one part shows. A later span of the same part takes over at its start.
struct Span
{
    double start, end;
    uint16_t offset, count; // A count of zero is the whole strip.
    uint16_t look, reserved;
};
struct Layer
{
    double start, end;
    uint16_t firstRange, ranges; // No ranges is the whole strip.
    uint16_t size;               // Lights in the ranges
    uint16_t look;
    uint8_t mode, amount, open, reserved; // An open layer lasts as long as its clip is visible.
    uint32_t reserved2;
};
struct Custom
{
    double colorClock, motionClock, brightClock, softenAt, softenFor; // Zero is no clock.
    uint16_t firstStop, size, head, trail, over, flags;
    uint8_t stops, along, softness, softenTo, peak, tail, rest, high, low, fade;
    uint16_t reserved;
};
struct Dark
{
    uint32_t mask[7];
    uint16_t firstRange, ranges;
};
struct Look
{
    uint32_t color, color2;
    uint16_t custom, heights, firstKey;
    uint8_t effect, speed, width, flags, keys, reserved;
};
struct Range
{
    uint16_t from, to; // Counted from 1. High to low travels toward the start.
};
struct HeightSet
{
    uint32_t first, count;
};
static_assert(sizeof(Directory) == 40 && sizeof(Tempo) == 32 && sizeof(Clip) == 64 && sizeof(Span) == 24 &&
                  sizeof(Layer) == 32 && sizeof(Custom) == 64 && sizeof(Dark) == 32 && sizeof(Look) == 20 &&
                  sizeof(Range) == 4 && sizeof(HeightSet) == 8,
              "Unexpected v7 layout");

enum Flags : uint16_t
{
    LOOP = 1,
    BACKWARD = 2,
    SOFTEN = 4,
    WITH_SHOW = 8,
    COLOR_COUNTS = 16,
    MOTION_COUNTS = 32,
    BRIGHT_COUNTS = 64,
    SOFTEN_COUNTS = 128,
    MOTION = 256,
    REVERSE = 512,
    CLOSED = 1024,
    ALL_FLAGS = 2047
};
enum Along : uint8_t { PATH, HEIGHT, TIME, HEAD };
enum Mode : uint8_t { REPLACE, MIX, SCALE, ADD };
constexpr uint8_t SOLID = 1, BEAT_PULSE = 19;

// ------------------------------------------------------------ arithmetic

/** A color channel is 0-65280: eight whole bits and eight fractional ones. */
struct Color
{
    uint16_t c[3];
};
constexpr uint32_t FULL = 255 * 256;
/** Places along a pattern have 18 fractional bits. Heights and times use 256 steps for one turn. */
constexpr int PLACE = 18;
constexpr uint32_t TURN = 256;

inline Color unpack(uint32_t rgb)
{
    return {{(uint16_t)((rgb >> 8) & 0xFF00), (uint16_t)(rgb & 0xFF00), (uint16_t)((rgb & 255) << 8)}};
}
inline double wrap(double a, double n)
{
    a = fmod(a, n);
    return a < 0 ? a + n : a;
}
inline double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/** Draws a receiver effect into a list of packed RGB colors. The sketch supplies it. */
typedef void (*DrawNative)(const Look &look, const LightKey *keys, uint32_t localMs, uint32_t durationMs,
                           uint16_t count, uint32_t *out);

struct Moment
{
    double ms, beats;
};

// ------------------------------------------------------------ one custom effect at one instant

class Sampler
{
public:
    void prepare(const Custom &effect, const uint32_t *stops, const Moment &now, uint32_t count,
                 const uint32_t *heightList, uint32_t heightCount)
    {
        e = &effect;
        lights = count;
        heights = effect.along == HEIGHT && heightCount == count ? heightList : nullptr;
        prepareMotion(now);
        prepareColor(stops, now);
        double wave = 1;
        if (e->brightClock > 0) wave = (1 - cos(turns(e->brightClock, BRIGHT_COUNTS, now) * 6.283185307179586)) / 2;
        const double level = e->low + (e->high - e->low) * wave;
        bright = (uint32_t)(level / 65025 * 16777216 + 0.5);
        // Everything that does not vary from light to light is worked out here.
        level16 = (FULL * bright) >> 16;
    }
    /** Returns the color, and how bright the effect is by itself from 0 to 65535. */
    inline uint32_t at(uint32_t led, Color &out)
    {
        int32_t behind = -1;
        uint32_t k = level16;
        if (moving)
        {
            behind = distance(led);
            k = (trail(behind) * bright) >> 16;
        }
        const Color rgb = steadyColor ? one : colorAt(led, behind);
        for (int i = 0; i < 3; i++) out.c[i] = (rgb.c[i] * k + 32768) >> 16;
        return k;
    }

private:
    const Custom *e;
    const uint32_t *heights;
    uint32_t lights, bright, level16;
    // Motion
    bool moving, lapped;
    uint32_t run, step;
    // Color
    bool steadyColor, loops;
    Color one;
    uint32_t size, shift, turn;
    int stopCount, cursor;
    uint32_t place[MAX_STOPS];
    uint8_t rgb[MAX_STOPS][3];
    struct Edge
    {
        uint32_t low, middle, width;
        float scale;
    } edge[MAX_STOPS]; // Edge i leads from stop i to the next one.

    double turns(double clock, uint16_t counts, const Moment &now) const
    {
        const double t = (e->flags & counts) ? now.beats : now.ms / 1000;
        return (t < 0 ? 0 : t) / clock;
    }

    void prepareMotion(const Moment &now)
    {
        moving = e->flags & MOTION;
        if (!moving) return;
        run = e->over ? e->over : lights;
        // Whole lights only. The small allowance keeps an exact step time from landing one light late.
        const double steps = floor(turns(e->motionClock, MOTION_COUNTS, now) * run + 1e-6);
        lapped = steps >= run;
        step = (uint32_t)(lapped ? fmod(steps, run) : steps);
    }
    /** Lights behind the leading one, or -1 when it has not come by yet. */
    inline int32_t distance(uint32_t led) const
    {
        uint32_t at = (e->flags & REVERSE) ? lights - 1 - led : led;
        if (e->over && lights > 1) at = at * (run - 1) / (lights - 1);
        int32_t behind = (int32_t)step - (int32_t)at;
        if (behind < 0) behind = lapped || (e->flags & CLOSED) ? behind + (int32_t)run : -1;
        return behind;
    }
    inline uint32_t trail(int32_t behind) const
    {
        if (behind < 0 || behind >= e->head + e->trail) return (uint32_t)e->rest << 8;
        if (behind < e->head) return (uint32_t)e->peak << 8;
        int32_t k = ((behind - e->head + 1) << 15) / e->trail;
        if (e->fade == 1) k = (k * (65536 - k)) >> 15;
        else if (e->fade == 2) k = (k * k) >> 15;
        return (uint32_t)(((int32_t)e->peak << 8) + ((((int32_t)e->tail - e->peak) * k) >> 7));
    }

    void prepareColor(const uint32_t *stops, const Moment &now)
    {
        stopCount = e->stops;
        cursor = 0;
        steadyColor = false;
        for (int i = 0; i < stopCount; i++)
        {
            const uint32_t v = stops[i];
            rgb[i][0] = v >> 16;
            rgb[i][1] = v >> 8;
            rgb[i][2] = v;
        }
        if (stopCount == 1)
        {
            steadyColor = true;
            one = unpack(stops[0]);
            return;
        }
        loops = (e->flags & LOOP) && e->along != HEAD;
        // One turn of a looping pattern. The step back to the first color is as long as an average step.
        const double whole = loops ? 100 + 100.0 / (stopCount - 1) : 100;
        const double passed =
            e->colorClock > 0 ? turns(e->colorClock, COLOR_COUNTS, now) * ((e->flags & BACKWARD) ? -1 : 1) : 0;
        double units; // Places in one whole pattern
        shift = 0;
        size = 0;
        if (e->along == PATH || (e->along == HEIGHT && !heights))
        {
            size = e->along == PATH && e->size ? e->size : lights;
            units = (e->flags & LOOP) ? size : size > 1 ? size - 1 : 1;
            shift = (uint32_t)(wrap(passed * size, size) * (1 << PLACE) + 0.5);
            if (shift >= size << PLACE) shift -= size << PLACE;
        }
        else if (e->along == HEAD) units = e->head + e->trail > 2 ? e->head + e->trail - 1 : 1;
        else
        {
            units = TURN;
            if (e->along == HEIGHT) shift = (uint32_t)(wrap(passed, 1) * (TURN << PLACE) + 0.5) % (TURN << PLACE);
        }
        const double scale = units * (1 << PLACE) / whole;
        double softness = e->softness;
        if (e->flags & SOFTEN)
        {
            const double since = ((e->flags & SOFTEN_COUNTS) ? now.beats : now.ms / 1000) - e->softenAt;
            const double k = since <= 0 ? 0 : e->softenFor > 0 ? clamp01(since / e->softenFor) : 1;
            softness += (e->softenTo - softness) * k;
        }
        turn = (uint32_t)(whole * scale + 0.5);
        for (int i = 0; i < stopCount; i++) place[i] = (uint32_t)((stops[i] >> 24) * scale + 0.5);
        for (int i = 0; i < stopCount; i++)
        {
            const double from = stops[i] >> 24, to = i + 1 < stopCount ? stops[i + 1] >> 24 : (stops[0] >> 24) + whole;
            const double middle = (from + to) / 2, width = (to - from) * softness / 100;
            edge[i].middle = (uint32_t)(middle * scale + 0.5);
            edge[i].width = (uint32_t)(width * scale + 0.5);
            edge[i].low = (uint32_t)((middle - width / 2) * scale + 0.5);
            edge[i].scale = edge[i].width ? 65536.0f / edge[i].width : 0;
        }
        if (e->along == TIME)
        {
            const double at = (e->flags & LOOP) ? wrap(passed, 1) : clamp01(passed);
            one = blend((uint32_t)(at * (TURN << PLACE) + 0.5));
            steadyColor = true;
        }
    }
    inline Color colorAt(uint32_t led, int32_t behind)
    {
        if (e->along == HEAD)
        {
            if (behind < 0 || behind >= e->head + e->trail) return stop(stopCount - 1);
            return blend((uint32_t)behind << PLACE);
        }
        if (heights)
        {
            if (heights[led] != UINT32_MAX)
            {
                uint32_t at = heights[led];
                if (e->colorClock > 0 || loops)
                {
                    if (at >= TURN << PLACE) at -= TURN << PLACE;
                    at = at >= shift ? at - shift : at + (TURN << PLACE) - shift;
                }
                return blend(at);
            }
            // A height nobody has drawn follows the path. It is rare, so it is worked out here.
            const uint32_t all = lights << PLACE;
            const uint32_t gone = (uint32_t)(((uint64_t)shift * lights) / TURN);
            const uint32_t on = led << PLACE;
            const uint32_t at = on >= gone ? on - gone : on + all - gone;
            const uint32_t units = loops ? lights : lights > 1 ? lights - 1 : 1;
            return blend((uint32_t)((uint64_t)at * TURN / units));
        }
        const uint32_t on = (led < size ? led : led % size) << PLACE;
        return blend(on >= shift ? on - shift : on + (size << PLACE) - shift);
    }
    inline Color stop(int i) const
    {
        return {{(uint16_t)(rgb[i][0] << 8), (uint16_t)(rgb[i][1] << 8), (uint16_t)(rgb[i][2] << 8)}};
    }
    /** The color at one place in the pattern. Neighboring lights nearly always use neighboring stops. */
    inline Color blend(uint32_t at)
    {
        while (cursor < stopCount && place[cursor] <= at) cursor++;
        while (cursor > 0 && place[cursor - 1] > at) cursor--;
        int a = cursor - 1, b = cursor;
        if (cursor == 0 || cursor == stopCount)
        {
            if (!loops) return stop(cursor ? stopCount - 1 : 0);
            if (!cursor) at += turn;
            a = stopCount - 1;
            b = 0;
        }
        const Edge &way = edge[a];
        if (!way.width) return stop(at < way.middle ? a : b);
        if (at <= way.low) return stop(a);
        const uint32_t into = at - way.low;
        if (into >= way.width) return stop(b);
        const int32_t mix = (int32_t)(into * way.scale);
        Color out;
        for (int i = 0; i < 3; i++)
            out.c[i] = (uint16_t)(((int32_t)rgb[a][i] << 8) + ((((int32_t)rgb[b][i] - rgb[a][i]) * mix) >> 8));
        return out;
    }
};

// ------------------------------------------------------------ the show

class Player
{
public:
    uint32_t endMs = 0;
    uint16_t clipCount = 0; // For this prop

    ~Player() { clear(); }
    void clear()
    {
        free(body);
        free(work);
        body = nullptr;
        work = nullptr;
        clipCount = 0;
        endMs = 0;
    }

    /** The reader is just past the prop table. The first part of the file is needed for the checksum. */
    template <class Reader>
    bool load(Reader &file, uint8_t prop, uint16_t ledCount)
    {
        clear();
        if (!read(file, prop, ledCount))
        {
            clear();
            return false;
        }
        return true;
    }

    /** Packed RGB colors before the prop's brightness limit, or null when nothing is playing. */
    const uint32_t *draw(double ms, DrawNative native)
    {
        if (!work) return nullptr;
        memset(sum, 0, leds * sizeof(Color));
        if (!compose(ms, native)) return nullptr;
        for (uint32_t i = 0; i < leds; i++)
        {
            const uint16_t *c = sum[i].c;
            scratch[i] = ((uint32_t)((c[0] + 128) >> 8) << 16) | ((uint32_t)((c[1] + 128) >> 8) << 8) | ((c[2] + 128) >> 8);
        }
        // Whatever was drawn, these stay off.
        for (int i = 0; i < dir->darks; i++)
            if (targets(darks[i].mask))
                each(ranges + darks[i].firstRange, darks[i].ranges, [&](uint32_t led, uint32_t) { scratch[led] = 0; });
        return scratch;
    }

private:
    uint8_t *body = nullptr, *work = nullptr;
    const Directory *dir = nullptr;
    const Tempo *tempos;
    const Clip *clips;
    const Span *spans;
    const Layer *layers;
    const Custom *customs;
    const Dark *darks;
    const Look *looks;
    const uint32_t *stops;
    const Range *ranges;
    const HeightSet *heightSets;
    const uint32_t *heights;
    const LightKey *keys;
    uint16_t *mine; // Clips for this prop, in priority order
    Color *sum, *shade;
    uint32_t *scratch;
    uint32_t leds = 0;
    uint8_t bucket = 0;
    uint32_t bit = 0;
    Sampler sampler;

    bool targets(const uint32_t *mask) const { return mask[bucket] & bit; }

    template <class Each>
    void each(const Range *list, uint32_t count, Each &&use) const
    {
        uint32_t place = 0;
        for (uint32_t r = 0; r < count; r++)
        {
            const int step = list[r].from > list[r].to ? -1 : 1;
            for (int n = list[r].from;; n += step)
            {
                if ((uint32_t)n <= leds) use((uint32_t)n - 1, place);
                place++;
                if (n == list[r].to) break;
            }
        }
    }

    static void add(uint32_t &hash, const uint8_t *data, size_t count)
    {
        for (size_t i = 0; i < count; i++) hash = (hash ^ data[i]) * 16777619u;
    }

    template <class Reader>
    bool read(Reader &file, uint8_t prop, uint16_t ledCount)
    {
        leds = ledCount;
        bucket = (prop - 1) / 32;
        bit = 1UL << ((prop - 1) % 32);
        const uint32_t total = file.size();
        if (!leds || leds > 4096 || total < PREFIX + sizeof(Directory)) return false;
        Directory head;
        if (!file.seek(PREFIX) || file.read((uint8_t *)&head, sizeof(head)) != sizeof(head)) return false;
        if (head.bytes < sizeof(head) || head.bytes > MAX_BODY || head.bytes % 8 ||
            (total != PREFIX + head.bytes && total != PREFIX + head.bytes + CUE_BYTES))
            return false;
        body = (uint8_t *)malloc(head.bytes);
        if (!body) return false;
        uint32_t hash = 2166136261u;
        if (!file.seek(0)) return false;
        for (uint32_t left = PREFIX; left;)
        {
            uint8_t part[64];
            const uint32_t n = left < sizeof(part) ? left : sizeof(part);
            if (file.read(part, n) != n) return false;
            add(hash, part, n);
            left -= n;
        }
        if (file.read(body, head.bytes) != head.bytes) return false;
        dir = (const Directory *)body;
        add(hash, body, 4);
        add(hash, body + 8, head.bytes - 8);
        if (hash != dir->check || !layout() || !valid()) return false;

        // One list of native colors, large enough for a layer that is longer than this strip.
        uint32_t longest = leds;
        for (int i = 0; i < dir->layers; i++)
            if (layers[i].size > longest) longest = layers[i].size;
        for (int i = 0; i < dir->clips; i++)
            if (targets(clips[i].mask)) clipCount++;
        work = (uint8_t *)malloc(longest * 4 + leds * 2 * sizeof(Color) + clipCount * 2);
        if (!work) return false;
        scratch = (uint32_t *)work;
        sum = (Color *)(scratch + longest);
        shade = sum + leds;
        mine = (uint16_t *)(shade + leds);
        clipCount = 0;
        double last = 0;
        for (int i = 0; i < dir->clips; i++)
        {
            if (!targets(clips[i].mask)) continue;
            mine[clipCount++] = i;
            if (clips[i].end > last) last = clips[i].end;
        }
        endMs = (uint32_t)ceil(last);
        return true;
    }

    bool layout()
    {
        const uint8_t *at = body + sizeof(Directory);
        const uint8_t *end = body + dir->bytes;
        bool fits = true;
        auto take = [&](auto &list, uint32_t count) {
            using Item = typename std::remove_reference<decltype(*list)>::type;
            list = (Item *)at;
            if (count > (uint32_t)(end - at) / sizeof(Item)) fits = false;
            else at += count * sizeof(Item);
        };
        take(tempos, dir->tempos);
        take(clips, dir->clips);
        take(spans, dir->spans);
        take(layers, dir->layers);
        take(customs, dir->customs);
        take(darks, dir->darks);
        take(heightSets, dir->heightSets);
        take(looks, dir->looks);
        take(stops, dir->stops);
        take(ranges, dir->ranges);
        take(heights, dir->heights);
        take(keys, dir->keys);
        return fits && end - at < 8 && !dir->reserved && !dir->reserved2;
    }

    static bool within(uint32_t first, uint32_t count, uint32_t total) { return first <= total && count <= total - first; }
    static bool time(double start, double end) { return start >= 0 && end > start && end <= 4294967295.0; }

    // A file that passes cannot make the player read outside its lists or divide by zero.
    bool valid() const
    {
        if (!dir->tempos || !dir->clips) return false;
        for (int i = 0; i < dir->tempos; i++)
        {
            const Tempo &t = tempos[i];
            if (!(t.msPerBeat >= 1 && t.msPerBeat <= 60000 && t.beatsPerMeasure >= 1 && t.beatsPerMeasure <= 255))
                return false;
            if (i ? !(t.startMs > tempos[i - 1].startMs && t.startBeat > tempos[i - 1].startBeat && t.startMs < 1e10)
                  : t.startMs != 0 || t.startBeat != 0)
                return false;
        }
        for (int i = 0; i < dir->clips; i++)
        {
            const Clip &c = clips[i];
            if (!time(c.start, c.end) || c.blend > 2 || c.hold > 1 || !(c.blendMs >= 0 && c.blendMs < 1e10) ||
                (c.blend && !(c.blendMs > 0)) || !c.spans || !within(c.firstSpan, c.spans, dir->spans) ||
                !within(c.firstLayer, c.layers, dir->layers))
                return false;
            if (i && (c.lane < clips[i - 1].lane || (c.lane == clips[i - 1].lane && c.start > clips[i - 1].start)))
                return false;
            // Parts sit side by side from the first light. Spans of one part are in time order.
            uint32_t next = 0;
            for (int j = 0; j < c.spans; j++)
            {
                const Span &s = spans[c.firstSpan + j];
                const Span *before = j ? &s - 1 : nullptr;
                const bool same = before && before->offset == s.offset && before->count == s.count;
                if (!time(s.start, s.end) || s.look >= dir->looks || s.reserved || (same && s.start < before->start) ||
                    (!same && s.offset != next) || (!s.count && s.offset))
                    return false;
                if (!same) next += s.count;
                if (!s.count && next) return false;
            }
            if (next && targets(c.mask) && next != leds) return false;
            if (!heightsFit(c)) return false;
        }
        for (int i = 0; i < dir->layers; i++)
        {
            const Layer &l = layers[i];
            if (!time(l.start, l.end) || l.look >= dir->looks || l.mode > ADD || l.amount > 100 || l.open > 1 ||
                l.reserved || l.reserved2 || !within(l.firstRange, l.ranges, dir->ranges) || l.size > 4096)
                return false;
            uint32_t size = 0;
            for (int r = 0; r < l.ranges; r++) size += length(ranges[l.firstRange + r]);
            if (size != l.size) return false;
        }
        for (int i = 0; i < dir->ranges; i++)
            if (!ranges[i].from || !ranges[i].to || ranges[i].from > 4096 || ranges[i].to > 4096) return false;
        for (int i = 0; i < dir->darks; i++)
            if (!within(darks[i].firstRange, darks[i].ranges, dir->ranges)) return false;
        for (int i = 0; i < dir->heightSets; i++)
            if (!within(heightSets[i].first, heightSets[i].count, dir->heights)) return false;
        for (uint32_t i = 0; i < dir->heights; i++)
            if (heights[i] > TURN << PLACE && heights[i] != UINT32_MAX) return false;
        for (int i = 0; i < dir->looks; i++)
        {
            const Look &l = looks[i];
            const bool own = l.custom != NONE;
            if (l.color > 0xFFFFFF || l.color2 > 0xFFFFFF || l.flags > 1 || l.reserved || l.keys > 16 || l.keys == 1 ||
                (own ? l.custom >= dir->customs || l.effect || l.keys
                     : l.effect > BEAT_PULSE || l.effect == 7 || l.effect == 8) ||
                (l.heights != NONE && l.heights >= dir->heightSets) || !within(l.firstKey, l.keys, dir->keys))
                return false;
            for (int k = 0; k < l.keys; k++)
            {
                const LightKey &key = keys[l.firstKey + k];
                if (key.brightness > 100 || key.speed < 3 || key.speed > 250 || key.width < 5 || key.width > 100 ||
                    key.curve > 4 || (k ? key.at <= keys[l.firstKey + k - 1].at : key.at) || key.at > 100 ||
                    (k == l.keys - 1 && key.at != 100))
                    return false;
            }
        }
        for (int i = 0; i < dir->customs; i++)
        {
            const Custom &c = customs[i];
            const auto clock = [](double v) { return v == 0 || (v >= 0.049 && v <= 3600); };
            if (!clock(c.colorClock) || !clock(c.motionClock) || !clock(c.brightClock) || !(c.softenAt >= 0 && c.softenAt <= 1e6) ||
                !(c.softenFor >= 0 && c.softenFor <= 1e6) || !c.stops || c.stops > MAX_STOPS || c.along > HEAD ||
                c.softness > 100 || c.softenTo > 100 || c.low > c.high || c.fade > 2 || c.flags > ALL_FLAGS || c.reserved ||
                c.size > 4096 || c.over > 4096 || c.head > 4096 || c.trail > 4096 ||
                !within(c.firstStop, c.stops, dir->stops) || (c.along == TIME && c.colorClock == 0) ||
                ((c.flags & MOTION) ? !c.head || c.motionClock == 0 : c.along == HEAD))
                return false;
            for (int s = 0; s < c.stops; s++)
            {
                const uint32_t at = stops[c.firstStop + s] >> 24;
                if (at > 100 || (s && at <= stops[c.firstStop + s - 1] >> 24)) return false;
            }
        }
        return true;
    }
    static uint32_t length(const Range &r) { return (r.from > r.to ? r.from - r.to : r.to - r.from) + 1; }
    /** Height lists are made for one prop design, so a clip that uses one has to match this strip. */
    bool heightsFit(const Clip &c) const
    {
        if (!targets(c.mask)) return true;
        const auto fits = [&](uint32_t look, uint32_t count) {
            const Look &l = looks[look];
            return l.heights == NONE || (l.heights < dir->heightSets && heightSets[l.heights].count == count);
        };
        for (int j = 0; j < c.spans; j++)
        {
            const Span &s = spans[c.firstSpan + j];
            if (!fits(s.look, s.count ? s.count : leds)) return false;
        }
        for (int j = 0; j < c.layers; j++)
        {
            const Layer &l = layers[c.firstLayer + j];
            if (l.look >= dir->looks || !fits(l.look, l.ranges ? l.size : leds)) return false;
        }
        return true;
    }

    // ------------------------------------------------------------ choosing and blending looks

    const Tempo &tempoAt(double ms) const
    {
        int i = dir->tempos - 1;
        while (i > 0 && ms < tempos[i].startMs) i--;
        return tempos[i];
    }
    double beatAt(double ms) const
    {
        if (ms < 0) ms = 0;
        const Tempo &t = tempoAt(ms);
        return t.startBeat + (ms - t.startMs) / t.msPerBeat;
    }

    /** The clip a track plays at this time, or the first one on any lower track. */
    const Clip *playing(double ms, uint16_t lane, bool lower) const
    {
        for (int i = 0; i < clipCount; i++)
        {
            const Clip &c = clips[mine[i]];
            if (c.lane < lane) continue;
            if (c.lane > lane && !lower) break;
            if (ms >= c.start && ms < c.end) return &c;
        }
        return nullptr;
    }

    /**
     * A blend mixes a clip with whatever showed just before it, which may be blending
     * too. Each step only scales what is below it, so the whole chain is a weighted
     * sum and needs no more memory however long it gets.
     */
    bool compose(double ms, DrawNative native)
    {
        const Clip *clip = playing(ms, 0, true);
        const bool lit = clip;
        double weight = 1;
        for (int depth = 0; clip && depth < MAX_CHAIN; depth++)
        {
            const double lasts = clip->blendMs < clip->end - clip->start ? clip->blendMs : clip->end - clip->start;
            const double since = ms - clip->start;
            if (!clip->blend || since >= lasts)
            {
                paint(*clip, ms, weight, native);
                break;
            }
            const double amount = since / lasts;
            if (clip->blend == 1)
            {
                paint(*clip, ms, weight * amount, native);
                weight *= 1 - amount;
            }
            else if (amount < 0.5) weight *= 1 - 2 * amount;
            else
            {
                paint(*clip, ms, weight * (2 * amount - 1), native);
                break;
            }
            // Its own track first, then the ones below.
            const double last = clip->start - 1;
            if (clip->hold) ms = last;
            const Clip *before = playing(last, clip->lane, false);
            clip = before ? before : playing(ms, clip->lane + 1, true);
        }
        return lit;
    }

    void paint(const Clip &clip, double ms, double weight, DrawNative native)
    {
        const uint32_t share = (uint32_t)(weight * 65536 + 0.5);
        if (!share) return;
        for (int i = 0; i < clip.spans; i++)
        {
            const Span &s = spans[clip.firstSpan + i];
            // Each part has one look at a time. The next one takes over when it starts.
            const auto same = [&](const Span &other) { return other.offset == s.offset && other.count == s.count; };
            if (i && same((&s)[-1]) && ms < s.start - 1e-6) continue;
            if (i + 1 < clip.spans && same((&s)[1]) && ms >= (&s)[1].start - 1e-6) continue;
            const uint32_t count = s.count ? s.count : leds;
            Color *part = shade + s.offset;
            show(looks[s.look], s.start, s.end, ms, count, native, [&](uint32_t led, const Color &c, uint32_t) { part[led] = c; },
                 [&](auto &&use) { for (uint32_t i = 0; i < count; i++) use(i, i); });
        }
        for (int i = 0; i < clip.layers; i++)
        {
            const Layer &l = layers[clip.firstLayer + i];
            if (ms < l.start || (!l.open && ms >= l.end)) continue;
            const int32_t amount = ((int32_t)l.amount * 32768 + 50) / 100;
            const uint8_t mode = l.mode;
            show(looks[l.look], l.start, l.end, ms, l.ranges ? l.size : leds, native,
                 [&](uint32_t led, const Color &own, uint32_t level) {
                     uint16_t *below = shade[led].c;
                     // How much of the light below a brightness layer keeps.
                     const uint32_t keep = mode == SCALE ? 65536 - ((((65536 - level) >> 1) * amount) >> 14) : 0;
                     for (int k = 0; k < 3; k++)
                     {
                         const int32_t v = below[k];
                         if (mode == REPLACE) below[k] = own.c[k];
                         else if (mode == MIX) below[k] = v + (((own.c[k] - v) * amount) >> 15);
                         else if (mode == SCALE) below[k] = ((uint32_t)v * keep) >> 16;
                         else
                         {
                             const uint32_t both = v + ((own.c[k] * (uint32_t)amount) >> 15);
                             below[k] = both > FULL ? FULL : both;
                         }
                     }
                 },
                 [&](auto &&use) {
                     if (l.ranges) each(ranges + l.firstRange, l.ranges, use);
                     else for (uint32_t i = 0; i < leds; i++) use(i, i);
                 });
        }
        for (uint32_t i = 0; i < leds; i++)
            for (int k = 0; k < 3; k++)
            {
                const uint32_t both = sum[i].c[k] + ((shade[i].c[k] * share + 32768) >> 16);
                sum[i].c[k] = both > FULL ? FULL : both;
            }
    }

    /** Draws one look. Walk names each strip address with its place along the look. */
    template <class Put, class Walk>
    void show(const Look &look, double start, double end, double ms, uint32_t count, DrawNative native, Put &&put, Walk &&walk)
    {
        if (look.custom != NONE)
        {
            const Custom &effect = customs[look.custom];
            const double from = (effect.flags & WITH_SHOW) ? 0 : start;
            const bool tall = look.heights != NONE;
            sampler.prepare(effect, stops + effect.firstStop, {ms - from, beatAt(ms) - beatAt(from)}, count,
                            tall ? heights + heightSets[look.heights].first : nullptr,
                            tall ? heightSets[look.heights].count : 0);
            walk([&](uint32_t led, uint32_t place) {
                Color c;
                const uint32_t level = sampler.at(place, c);
                put(led, c, level);
            });
            return;
        }
        if ((look.effect == SOLID && !look.keys) || look.effect == BEAT_PULSE || !look.effect)
        {
            Color c = unpack(look.effect ? look.color : 0);
            if (look.effect == BEAT_PULSE) c = beat(c, start, ms);
            const uint32_t level = brightest(c);
            walk([&](uint32_t led, uint32_t) { put(led, c, level); });
            return;
        }
        const double local = ms - start, length = end - start;
        native(look, keys + look.firstKey, local > 0 ? (uint32_t)(local + 0.5) : 0, length > 1 ? (uint32_t)(length + 0.5) : 1,
               count, scratch);
        walk([&](uint32_t led, uint32_t place) {
            const Color c = unpack(scratch[place]);
            put(led, c, brightest(c));
        });
    }
    static uint32_t brightest(const Color &c)
    {
        uint32_t v = c.c[0] > c.c[1] ? c.c[0] : c.c[1];
        if (c.c[2] > v) v = c.c[2];
        return v + (v >> 8) + (v >> 15); // 65280 is full, which is 65536 here
    }
    /** A flash on every count, brighter on the first count of a measure. */
    Color beat(Color c, double start, double ms) const
    {
        const double b = beatAt(ms), first = beatAt(start);
        const double hit = first + floor(b - first + 1e-6);
        if (b - hit >= 0.27) return {{0, 0, 0}};
        int i = dir->tempos - 1;
        while (i > 0 && hit < tempos[i].startBeat - 1e-9) i--;
        const double measures = (hit - tempos[i].startBeat) / tempos[i].beatsPerMeasure;
        if (fabs(measures - floor(measures + 1e-9)) * tempos[i].beatsPerMeasure < 1e-6) return c;
        for (auto &v : c.c) v = ((uint32_t)v * 36045 + 32768) >> 16;
        return c;
    }
};
} // namespace layered
