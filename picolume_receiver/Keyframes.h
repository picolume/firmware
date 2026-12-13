#pragma once
#include <stdint.h>
#include <string.h>

struct __attribute__((packed)) LightKey
{
    uint16_t event;
    uint8_t at, brightness, r, g, b, speed, width, curve;
};
static_assert(sizeof(LightKey) == 10, "Unexpected keyframe layout");

struct AnimationSample
{
    uint32_t rgb;
    float speed, width;
    uint8_t brightness;
};

// Speed is integrated from the beginning of the event. This keeps motion
// continuous during a ramp and allows random access after a remote cue.
inline AnimationSample sampleKeys(const LightKey *keys, uint8_t count, float at)
{
    float integral = 0;
    for (uint8_t i = 1; i < count; i++)
    {
        const LightKey &a = keys[i - 1], &b = keys[i];
        float span = b.at - a.at;
        float t = at >= b.at ? 1.0f : (at - a.at) / span;
        float value = t, area = t * t / 2;
        switch (a.curve)
        {
        case 1: // Smooth
            value = t * t * (3 - 2 * t);
            area = t * t * t * (1 - t / 2);
            break;
        case 2:
            value = t * t;
            area = t * t * t / 3;
            break;
        case 3:
            value = t * (2 - t);
            area = t * t * (1 - t / 3);
            break;
        case 4: // Hold
            value = t == 1 ? 1 : 0;
            area = 0;
            break;
        }
        integral += span * (a.speed * t + (b.speed - a.speed) * area);
        if (at <= b.at || i == count - 1)
        {
            auto mix = [value](int x, int y) -> uint32_t { return (uint32_t)(x + (y - x) * value + 0.5f); };
            uint32_t rgb = (mix(a.r, b.r) << 16) | (mix(a.g, b.g) << 8) | mix(a.b, b.b);
            return {rgb, at > 0 ? integral / at : (float)a.speed,
                    (a.width + (b.width - a.width) * value) * 2.55f,
                    (uint8_t)mix(a.brightness, b.brightness)};
        }
    }
    return {};
}

template<int Events>
struct AnimationTable
{
    static constexpr int capacity = 1024;
    LightKey keys[capacity];
    uint16_t start[Events];
    uint8_t size[Events];

    template<class Reader>
    bool load(Reader &file, uint16_t total, uint16_t events)
    {
        memset(size, 0, sizeof(size));
        if (total > capacity || events > Events) return false;
        for (int i = 0; i < total; i++)
        {
            LightKey &k = keys[i];
            if (file.read((uint8_t *)&k, sizeof(k)) != sizeof(k) ||
                k.event >= events || k.at > 100 || k.brightness > 100 ||
                k.speed < 3 || k.speed > 250 || k.width < 5 || k.width > 100 || k.curve > 4)
                return false;
            if (!i || k.event != keys[i - 1].event)
            {
                if (k.at || (i && (k.event < keys[i - 1].event || keys[i - 1].at != 100))) return false;
                start[k.event] = i;
            }
            else if (k.at <= keys[i - 1].at) return false;
            if (++size[k.event] > 16) return false;
        }
        return total == 0 || keys[total - 1].at == 100;
    }
};
