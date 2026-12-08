// B方式: ブルーム (明るい所が周りににじむ光) の縮小・拡大のシェーダ
// 式は core の bloom.cpp (compute_bloom) を写したもの。変えるときは両方をそろえる。
//   psprefilter: 1/2 に縮小しながら、なめらかなしきい値で明るい所を抜き出す
//   psdown     : 1/2 に縮小 (中心 4 + 斜め 4 方向の 8 タップ)
//   psup       : 2 倍に拡大 (テント 8 タップ) して、同じ大きさの縮小結果と scatter で混ぜる
// 全画面三角形 1 枚 (頂点バッファなし、Draw(3))。サンプラは LINEAR + CLAMP (core の sample_bilinear と同じ)
Texture2D<float4> src : register(t0);   // 読む画像 (縮小: 1 段大きい画像、拡大: 1 段小さい拡大結果)
Texture2D<float4> base : register(t1);  // 拡大のときだけ: 同じ大きさの縮小結果
SamplerState linear_clamp : register(s0);

cbuffer Bloom : register(b0) {
    float2 src_size;  // 読む画像の大きさ (px)
    float2 dst_size;  // 書く画像の大きさ (px)
    float threshold;
    float knee;
    float scatter;
    float pad;
};

float4 vsmain(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float3 tap(float2 uv) { return src.SampleLevel(linear_clamp, uv, 0).rgb; }

float3 downsample(float2 uv) {
    float2 o = 1.0 / src_size;
    float3 s = tap(uv) * 4.0;
    s += tap(uv + float2(-o.x, -o.y));
    s += tap(uv + float2(o.x, -o.y));
    s += tap(uv + float2(-o.x, o.y));
    s += tap(uv + float2(o.x, o.y));
    return s / 8.0;
}

// core の bloom_prefilter と同じ (Unity の Bloom のなめらかなしきい値)
float3 prefilter(float3 c) {
    float br = max(c.r, max(c.g, c.b));
    float k = max(threshold * saturate(knee), 1e-5);
    float rq = clamp(br - threshold + k, 0.0, 2.0 * k);
    rq = rq * rq / (4.0 * k + 1e-5);
    float contrib = max(rq, br - threshold) / max(br, 1e-5);
    return c * contrib;
}

float4 psprefilter(float4 pos : SV_Position) : SV_Target {
    return float4(prefilter(downsample(pos.xy / dst_size)), 0.0);
}

float4 psdown(float4 pos : SV_Position) : SV_Target {
    return float4(downsample(pos.xy / dst_size), 0.0);
}

float4 psup(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy / dst_size;
    float2 h = 0.5 / src_size;
    float3 s = tap(uv + float2(-2.0 * h.x, 0.0));
    s += tap(uv + float2(2.0 * h.x, 0.0));
    s += tap(uv + float2(0.0, -2.0 * h.y));
    s += tap(uv + float2(0.0, 2.0 * h.y));
    s += tap(uv + float2(-h.x, -h.y)) * 2.0;
    s += tap(uv + float2(h.x, -h.y)) * 2.0;
    s += tap(uv + float2(-h.x, h.y)) * 2.0;
    s += tap(uv + float2(h.x, h.y)) * 2.0;
    float3 up = s / 12.0;
    float3 d = base.SampleLevel(linear_clamp, uv, 0).rgb;  // 同じ大きさなので画素の中心をそのまま読む
    return float4(lerp(d, up, scatter), 0.0);
}
