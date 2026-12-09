#include "text3d/perf_stats.hpp"

#include <algorithm>
#include <cmath>

namespace text3d {

void PerfStat::add(double ms) {
    if (!std::isfinite(ms) || ms < 0.0) return;
    max = count == 0 ? ms : std::max(max, ms);
    sum += ms;
    ++count;
}

double PerfStat::average() const { return count > 0 ? sum / count : 0.0; }

bool PerfWindow::tick(double now_s) {
    if (!started_ || now_s < start_s_) {
        started_ = true;
        start_s_ = now_s;
        return false;
    }
    if (now_s - start_s_ < interval_s_) return false;
    start_s_ = now_s;
    return true;
}

double PerfWindow::elapsed(double now_s) const { return started_ ? std::max(0.0, now_s - start_s_) : 0.0; }

}  // namespace text3d
