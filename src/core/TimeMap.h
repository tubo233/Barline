// Conversions between ticks, seconds and bar:beat positions for one project snapshot.
#pragma once

#include "Model.h"

namespace bl
{

struct BarBeat
{
    int bar = 1; // 1-based
    double beat = 1.0; // 1-based, in units of the time signature's denominator; 2.5 = half way through beat 2
};

class TimeMap
{
public:
    explicit TimeMap (const Project&);

    double tickToSeconds (double tick) const;
    double secondsToTick (double seconds) const; // inverse; clamps negative input to 0
    double bpmAt (Tick) const;

    TimeSigEvent timeSigAt (Tick) const;
    Tick barStart (int bar) const; // bar >= 1; valid beyond the end of the song
    Tick barLength (int bar) const;
    int barAt (Tick) const; // 1-based; negative ticks -> 1
    BarBeat toBarBeat (Tick) const;
    Tick fromBarBeat (int bar, double beat) const; // rounds to the nearest tick; beats beyond the bar carry over
    Tick beatTicks (int bar) const; // length of one denominator unit

    int ppq() const { return ppq_; }

private:
    struct TempoSpan { Tick tick; double seconds; double secondsPerTick; double bpm; };
    struct SigSpan { Tick tick; int bar; int num; int den; Tick barTicks; Tick beatTicks; };
    int ppq_;
    std::vector<TempoSpan> tempo_;
    std::vector<SigSpan> sig_;
};

} // namespace bl
