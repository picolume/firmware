#pragma once
#include <stdint.h>

// Controls for a remote with a single button. It depends on nothing from Arduino.
//
//   Stopped           a press plays from the start
//   Near a cue        a press moves the show to that cue, once
//   Elsewhere         a press does nothing, so a bump cannot upset a show
//   Two quick presses move to the next cue from anywhere
//   Held              stops, unless that same press started the show
class OneButton
{
public:
    static const uint32_t NEAR_MS = 10000; // how early or late a press may be for a cue
    static const uint32_t DOUBLE_MS = 500;
    static const uint32_t HOLD_MS = 1500;
    static const uint32_t SETTLE_MS = 10;  // a shorter contact is noise
    static const uint32_t RELEASE_MS = 50; // contacts bounce as they open
    static const uint32_t UNUSED = 0xFFFFFFFF;

    // Changes the show clock to match the button. `cue` is 0 for none, or 1 to 4.
    void update(bool low, uint32_t now, const uint32_t (&cues)[4], bool &playing, uint32_t &time, uint8_t &cue)
    {
        if (low)
        {
            if (!contact_ && !down_)
                firstLow_ = now;
            contact_ = true;
            lastLow_ = now;
            if (!down_ && now - firstLow_ >= SETTLE_MS)
            {
                down_ = true;
                press(now - firstLow_, cues, playing, time, cue);
            }
            if (down_ && mayStop_ && now - firstLow_ >= HOLD_MS)
                stop(playing, time, cue);
        }
        else
        {
            contact_ = false;
            if (down_ && now - lastLow_ >= RELEASE_MS)
                down_ = false;
        }
    }

    void stop(bool &playing, uint32_t &time, uint8_t &cue)
    {
        playing = false;
        time = 0;
        cue = 0;
        mayStop_ = false;
    }

    // The cue a press would move to now, or 0.
    uint8_t ready(const uint32_t (&cues)[4], uint32_t time) const
    {
        uint8_t best = 0;
        uint32_t nearest = NEAR_MS + 1;
        for (uint8_t i = 0; i < 4; i++)
        {
            if (cues[i] == UNUSED || cues[i] <= reached_)
                continue;
            uint32_t off = cues[i] > time ? cues[i] - time : time - cues[i];
            if (off < nearest)
            {
                nearest = off;
                best = i + 1;
            }
        }
        return best;
    }

    // The first cue still to come, or 0.
    static uint8_t next(const uint32_t (&cues)[4], uint32_t time)
    {
        uint8_t best = 0;
        for (uint8_t i = 0; i < 4; i++)
            if (cues[i] != UNUSED && cues[i] > time && (!best || cues[i] < cues[best - 1]))
                best = i + 1;
        return best;
    }

private:
    bool contact_ = false, down_ = false, mayStop_ = false, started_ = false;
    uint32_t firstLow_ = 0, lastLow_ = 0, lastPress_ = 0;
    uint32_t reached_ = 0; // the time of the last cue used in this run

    // `ago` is how long the button has been down. The show counts from the touch itself.
    void press(uint32_t ago, const uint32_t (&cues)[4], bool &playing, uint32_t &time, uint8_t &cue)
    {
        bool again = firstLow_ - lastPress_ <= DOUBLE_MS;
        lastPress_ = firstLow_;
        if (!playing)
        {
            playing = true;
            time = ago;
            cue = 0;
            reached_ = 0;
            mayStop_ = false;
            started_ = true;
            return;
        }
        mayStop_ = true;
        // A second tap on the press that started the show is a slip, not a skip.
        bool slip = again && started_;
        started_ = slip;
        if (slip)
            return;
        uint8_t to = again ? next(cues, time) : ready(cues, time);
        if (!to)
            return;
        cue = to;
        reached_ = cues[to - 1];
        time = reached_ + ago;
    }
};
