#include <doctest.h>

#include <cmath>
#include <limits>

#include "text3d/perf_stats.hpp"

using namespace text3d;

TEST_CASE("重さの計測: 回数・平均・最大") {
    PerfStat s;
    CHECK(s.count == 0);
    CHECK(s.average() == 0.0);
    s.add(2.0);
    s.add(4.0);
    s.add(3.0);
    CHECK(s.count == 3);
    CHECK(s.average() == doctest::Approx(3.0));
    CHECK(s.max == doctest::Approx(4.0));
    s.reset();
    CHECK(s.count == 0);
    CHECK(s.max == 0.0);
}

TEST_CASE("重さの計測: 測れなかった値は数えない") {
    PerfStat s;
    s.add(-1.0);
    s.add(std::numeric_limits<double>::quiet_NaN());
    s.add(std::numeric_limits<double>::infinity());
    CHECK(s.count == 0);
    s.add(0.0);
    CHECK(s.count == 1);
    CHECK(s.max == 0.0);
}

TEST_CASE("重さの計測: 区切りは interval ごと") {
    PerfWindow w(1.0);
    CHECK_FALSE(w.tick(10.0));  // 始めるだけ
    CHECK_FALSE(w.tick(10.5));
    CHECK(w.elapsed(10.5) == doctest::Approx(0.5));
    CHECK(w.tick(11.0));
    CHECK_FALSE(w.tick(11.9));
    CHECK(w.tick(12.2));
    // 時計が戻ったら始め直す
    CHECK_FALSE(w.tick(5.0));
    CHECK(w.tick(6.0));
    w.restart();
    CHECK(w.elapsed(100.0) == 0.0);
    CHECK_FALSE(w.tick(100.0));
}
