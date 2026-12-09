#pragma once
// 3Dテキスト コア: 重さの計測の集計 (S0)
//
// 1 フレームごとの時間 (ms) をためて、一定時間ごとに「回数・平均・最大」をまとめてログに出すための小さな部品。
// プラグイン層は steady_clock の値を渡すだけにして、集計の決まりはここで単体テストする。
namespace text3d {

// ある工程の時間の集計。負の値・NaN・無限大は「測れなかった」として数えない
struct PerfStat {
    int count = 0;
    double sum = 0.0;
    double max = 0.0;

    void add(double ms);
    double average() const;  // 1 回も無ければ 0
    void reset() { *this = PerfStat{}; }
};

// まとめを出す区切り。tick(今の秒) が interval_s 以上たっていたら true を返し、次の区切りを始める。
// 最初の tick は区切りを始めるだけで false
class PerfWindow {
public:
    explicit PerfWindow(double interval_s = 1.0) : interval_s_(interval_s) {}
    bool tick(double now_s);
    double elapsed(double now_s) const;  // 今の区切りが始まってからの秒 (始まっていなければ 0)
    void restart() { started_ = false; }

private:
    double interval_s_;
    double start_s_ = 0.0;
    bool started_ = false;
};

}  // namespace text3d
