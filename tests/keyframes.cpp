// Host-only checks for the receiver's show loader and easing math.
#include "../picolume_receiver/Keyframes.h"
#include <cassert>
#include <cmath>
#include <initializer_list>
#include <vector>

struct Reader
{
    std::vector<LightKey> keys;
    size_t position = 0;
    size_t read(uint8_t *out, size_t bytes)
    {
        if (position == keys.size() || bytes != sizeof(LightKey)) return 0;
        memcpy(out, &keys[position++], bytes);
        return bytes;
    }
};

int main()
{
    AnimationTable<512> table{};
    LightKey a{1, 0, 0, 255, 0, 0, 10, 5, 1};
    LightKey b{1, 100, 100, 0, 0, 255, 200, 95, 1};
    Reader valid{{a, b}};
    assert(table.load(valid, 2, 3));
    assert(!table.size[0] && table.size[1] == 2 && !table.size[2]);
    const LightKey *keys = table.keys + table.start[1];
    const auto half = sampleKeys(keys, 2, 50);
    assert(half.rgb == 0x800080 && half.brightness == 50);
    assert(std::abs(half.width - 127.5f) < 0.001f);
    assert(std::abs(half.speed - (10 + 190 * 0.1875f)) < 0.001f);
    assert(std::abs(sampleKeys(keys, 2, 100).speed - 105) < 0.001f);

    const int expected[] = {25, 16, 6, 44, 0};
    for (int i = 0; i < 5; ++i)
    {
        table.keys[0].curve = i;
        assert(sampleKeys(keys, 2, 25).brightness == expected[i]);
        assert(sampleKeys(keys, 2, 100).brightness == 100);
    }
    // Loading an older file must discard previous animation assignments.
    assert(table.load(valid, 0, 3) && !table.size[1]);
    auto rejects = [&](std::initializer_list<LightKey> records) {
        Reader reader{records};
        assert(!table.load(reader, records.size(), 3));
    };
    rejects({a});
    rejects({b, a});
    rejects({a, a, b});
    rejects({a, b, a, b});
    auto invalid = a;
    invalid.event = 3;
    rejects({invalid, b});
    invalid = a;
    invalid.curve = 5;
    rejects({invalid, b});
    invalid = a;
    invalid.brightness = 101;
    rejects({invalid, b});
    Reader shortFile{{a}};
    assert(!table.load(shortFile, 2, 3));
    assert(!table.load(shortFile, 1025, 3));
}
