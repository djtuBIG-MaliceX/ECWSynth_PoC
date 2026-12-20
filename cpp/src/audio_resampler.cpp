#include "audio.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace ecwcli {

LinearResampler::LinearResampler(int srcRate, int dstRate)
    : ratio_(static_cast<double>(srcRate) / static_cast<double>(dstRate))
{
}

std::vector<std::int16_t> LinearResampler::process(
    const std::int16_t* interleaved, std::size_t frameCount)
{
    std::vector<std::int16_t> out;
    if (frameCount == 0)
        return out;
    double t = t_;
    while (t < static_cast<double>(frameCount)) {
        const std::size_t i = static_cast<std::size_t>(t);
        const double frac = t - static_cast<double>(i);
        for (int channel = 0; channel < 2; ++channel) {
            const double a = interleaved[i * 2 + channel];
            const double b = (i + 1 < frameCount)
                ? interleaved[(i + 1) * 2 + channel] : a;
            double value = a * (1.0 - frac) + b * frac;
            value = std::max(-32768.0, std::min(32767.0, value));
            out.push_back(static_cast<std::int16_t>(value));
        }
        t += ratio_;
    }
    t_ = t - static_cast<double>(frameCount);
    return out;
}

} // namespace ecwcli
