#include "TimeMap.h"

#include <algorithm>
#include <cmath>

namespace bl
{

namespace
{

Tick computeBeatTicks (int ppq, int den)
{
    const double exact = 4.0 * static_cast<double> (ppq) / static_cast<double> (den);
    return std::max<Tick> (1, static_cast<Tick> (std::llround (exact)));
}

Tick computeBarTicks (int ppq, int num, int den)
{
    const Tick beat = computeBeatTicks (ppq, den);
    if ((4LL * ppq) % den == 0)
        return std::max<Tick> (1, static_cast<Tick> (num) * beat);
    const double exact = 4.0 * static_cast<double> (ppq) * static_cast<double> (num) / static_cast<double> (den);
    return std::max<Tick> (1, static_cast<Tick> (std::llround (exact)));
}

} // namespace

TimeMap::TimeMap (const Project& project)
    : ppq_ (std::max (1, project.ppq))
{
    // Build normalized tempo spans starting at tick 0.
    std::vector<TempoEvent> tempos = project.tempos;
    if (tempos.empty())
        tempos.push_back (TempoEvent {});
    std::stable_sort (tempos.begin(), tempos.end(),
                      [] (const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });

    std::vector<TempoEvent> cleanTempos;
    for (const auto& t : tempos)
    {
        if (t.bpm <= 0.0 || ! std::isfinite (t.bpm))
            continue;
        const Tick tick = std::max<Tick> (0, t.tick);
        if (! cleanTempos.empty() && cleanTempos.back().tick == tick)
            cleanTempos.back().bpm = t.bpm;
        else
            cleanTempos.push_back ({ tick, t.bpm });
    }
    if (cleanTempos.empty())
        cleanTempos.push_back ({ 0, 120.0 });
    else if (cleanTempos.front().tick > 0)
        cleanTempos.insert (cleanTempos.begin(), { 0, cleanTempos.front().bpm });

    double seconds = 0.0;
    for (std::size_t i = 0; i < cleanTempos.size(); ++i)
    {
        const auto& cur = cleanTempos[i];
        if (i > 0)
        {
            const auto& prev = tempo_.back();
            seconds += static_cast<double> (cur.tick - prev.tick) * prev.secondsPerTick;
        }
        const double spt = 60.0 / (cur.bpm * static_cast<double> (ppq_));
        tempo_.push_back ({ cur.tick, seconds, spt, cur.bpm });
    }

    // Build normalized time-signature spans starting at bar 1, tick 0.
    std::vector<TimeSigEvent> sigs = project.timeSigs;
    if (sigs.empty())
        sigs.push_back (TimeSigEvent {});
    std::stable_sort (sigs.begin(), sigs.end(),
                      [] (const TimeSigEvent& a, const TimeSigEvent& b) { return a.tick < b.tick; });

    std::vector<TimeSigEvent> cleanSigs;
    for (const auto& s : sigs)
    {
        if (s.num < 1 || s.den < 1)
            continue;
        const Tick tick = std::max<Tick> (0, s.tick);
        if (! cleanSigs.empty() && cleanSigs.back().tick == tick)
        {
            cleanSigs.back().num = s.num;
            cleanSigs.back().den = s.den;
        }
        else
        {
            cleanSigs.push_back ({ tick, s.num, s.den });
        }
    }
    if (cleanSigs.empty())
        cleanSigs.push_back ({ 0, 4, 4 });
    else if (cleanSigs.front().tick > 0)
        cleanSigs.insert (cleanSigs.begin(), { 0, 4, 4 });

    int curBar = 1;
    for (std::size_t i = 0; i < cleanSigs.size(); ++i)
    {
        const auto& s = cleanSigs[i];
        if (i > 0)
        {
            const auto& prev = sig_.back();
            const Tick dt = s.tick - prev.tick;
            // Round up partial bars if an imported file places a signature change mid-bar.
            const Tick bars = std::max<Tick> (1, (dt + prev.barTicks - 1) / prev.barTicks);
            curBar += static_cast<int> (bars);
        }
        const Tick bTicks = computeBeatTicks (ppq_, s.den);
        const Tick barT = computeBarTicks (ppq_, s.num, s.den);
        sig_.push_back ({ s.tick, curBar, s.num, s.den, barT, bTicks });
    }
}

double TimeMap::tickToSeconds (double tick) const
{
    if (tick <= 0.0)
        return 0.0;
    const auto it = std::upper_bound (tempo_.begin(), tempo_.end(), tick,
                                      [] (double t, const TempoSpan& s) { return t < static_cast<double> (s.tick); });
    const auto& span = *(it == tempo_.begin() ? it : std::prev (it));
    return span.seconds + (tick - static_cast<double> (span.tick)) * span.secondsPerTick;
}

double TimeMap::secondsToTick (double seconds) const
{
    if (seconds <= 0.0)
        return 0.0;
    const auto it = std::upper_bound (tempo_.begin(), tempo_.end(), seconds,
                                      [] (double sec, const TempoSpan& s) { return sec < s.seconds; });
    const auto& span = *(it == tempo_.begin() ? it : std::prev (it));
    return static_cast<double> (span.tick) + (seconds - span.seconds) / span.secondsPerTick;
}

double TimeMap::bpmAt (Tick tick) const
{
    if (tick <= 0)
        return tempo_.front().bpm;
    const auto it = std::upper_bound (tempo_.begin(), tempo_.end(), tick,
                                      [] (Tick t, const TempoSpan& s) { return t < s.tick; });
    return (it == tempo_.begin() ? it : std::prev (it))->bpm;
}

TimeSigEvent TimeMap::timeSigAt (Tick tick) const
{
    if (tick <= 0)
        return { sig_.front().tick, sig_.front().num, sig_.front().den };
    const auto it = std::upper_bound (sig_.begin(), sig_.end(), tick,
                                      [] (Tick t, const SigSpan& s) { return t < s.tick; });
    const auto& span = *(it == sig_.begin() ? it : std::prev (it));
    return { span.tick, span.num, span.den };
}

Tick TimeMap::barStart (int bar) const
{
    if (bar <= 1)
        return 0;
    const auto it = std::upper_bound (sig_.begin(), sig_.end(), bar,
                                      [] (int b, const SigSpan& s) { return b < s.bar; });
    const auto& span = *(it == sig_.begin() ? it : std::prev (it));
    return span.tick + static_cast<Tick> (bar - span.bar) * span.barTicks;
}

Tick TimeMap::barLength (int bar) const
{
    const int b = std::max (1, bar);
    const auto it = std::upper_bound (sig_.begin(), sig_.end(), b,
                                      [] (int v, const SigSpan& s) { return v < s.bar; });
    return (it == sig_.begin() ? it : std::prev (it))->barTicks;
}

int TimeMap::barAt (Tick tick) const
{
    if (tick <= 0)
        return 1;
    const auto it = std::upper_bound (sig_.begin(), sig_.end(), tick,
                                      [] (Tick t, const SigSpan& s) { return t < s.tick; });
    const auto& span = *(it == sig_.begin() ? it : std::prev (it));
    const int bar = span.bar + static_cast<int> ((tick - span.tick) / span.barTicks);
    // Clamp if tick sits in a truncated partial bar right before a mid-bar time signature change.
    if (it != sig_.end() && bar >= it->bar)
        return std::max (span.bar, it->bar - 1);
    return bar;
}

BarBeat TimeMap::toBarBeat (Tick tick) const
{
    if (tick <= 0)
        return { 1, 1.0 };
    const int bar = barAt (tick);
    const Tick start = barStart (bar);
    const Tick bTicks = beatTicks (bar);
    return { bar, 1.0 + static_cast<double> (tick - start) / static_cast<double> (bTicks) };
}

Tick TimeMap::fromBarBeat (int bar, double beat) const
{
    const int b = std::max (1, bar);
    const Tick start = barStart (b);
    const Tick bTicks = beatTicks (b);
    const Tick result = start + static_cast<Tick> (std::llround ((beat - 1.0) * static_cast<double> (bTicks)));
    return std::max<Tick> (0, result);
}

Tick TimeMap::beatTicks (int bar) const
{
    const int b = std::max (1, bar);
    const auto it = std::upper_bound (sig_.begin(), sig_.end(), b,
                                      [] (int v, const SigSpan& s) { return v < s.bar; });
    return (it == sig_.begin() ? it : std::prev (it))->beatTicks;
}

} // namespace bl
