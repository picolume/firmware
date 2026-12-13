#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Isolated from playback. Tests are addressed to one physical board in CONFIG mode.
struct LightTest
{
    unsigned pattern, total, type, order, cap, offset, count, rgb;
    static constexpr uint32_t duration = 5000;

    bool parse(const char *line, const char *board, unsigned prop)
    {
        char uid[17], extra;
        unsigned id;
        if (sscanf(line, "PL5 %16s %3u %1u %4u %1u %1u %3u %4u %4u %6x%c",
                   uid, &id, &pattern, &total, &type, &order, &cap, &offset, &count, &rgb, &extra) != 10)
            return false;
        return strcmp(board, uid) == 0 && id == prop && pattern <= 3 &&
               total >= 1 && total <= 4096 && type <= 5 && order <= 5 &&
               cap <= 255 && count >= 1 && offset + count <= total && rgb <= 0xffffff;
    }

    // At most 16 simultaneous pixels, even on a large prop.
    bool lit(unsigned local, uint32_t elapsed) const
    {
        if (elapsed >= duration || local >= count) return false;
        if (pattern == 1) return local == 0 || local == count - 1;
        if (pattern == 2) {
            const unsigned head = (elapsed % 2500) * count / 2500;
            return local <= head && head - local < (count + 255) / 256;
        }
        if (pattern == 3) return local % ((count + 15) / 16) == 0;
        return false;
    }
};
