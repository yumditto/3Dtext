// B方式: HDR の描画結果をトーンマップして object 画像へ書き込むシェーダ (vsmain / psmain)
// 全画面三角形 1 枚 (頂点バッファなし、Draw(3))
// 仮定: 本体の object 画像はガンマ済み (sRGB 相当) の値を期待している。検証 #12 で画素形式を見てから見直す
Texture2D<float4> src : register(t0);
Texture2D<float4> bloom : register(t1);  // ブルームのにじみ (1/2 の大きさ)。bloom_intensity > 0 のときだけ
Texture2D<float4> glint : register(t2);  // グリントの筋 (1/2 の大きさ)。glint_intensity > 0 のときだけ
Texture2D<float4> seeds : register(t3);  // 外側発光: 一番近い形の中の画素の座標 (全体の大きさ)。outer_intensity > 0 のときだけ
SamplerState linear_clamp : register(s0);

cbuffer Post : register(b0) {
    uint tonemap;  // 0 = 切り捨て, 1 = ACES 近似
    float gamma;   // 出力のガンマ (1/2.2 など。1 なら変換なし)
    float bloom_intensity;
    float glint_intensity;
    float2 out_size;  // 出力の大きさ (px)
    float2 pad2;
    float3 outer_color;  // 外側発光 (core の apply_outer_glow)。outer_intensity 0 ならなし
    float outer_intensity;
    float outer_width;  // 幅 (px)
    float outer_softness;
    float2 pad3;
};

float4 vsmain(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// 画素ごとの揺らぎ -0.5〜0.5 (interleaved gradient noise, Jimenez 2014)
float dither(float2 p) {
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))) - 0.5;
}

float3 aces(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// 乗算済みαのまま出力する (本体の画像は乗算済みα: SDK の VERTEX_COLOR のコメント・サンプル case 3)
float4 psmain(float4 pos : SV_Position) : SV_Target {
    float4 c = src.Load(int3(pos.xy, 0));
    if (outer_intensity > 0.0 && outer_width > 0.0) {
        // 形の後ろに重ねる (core の apply_outer_glow と同じ)
        float2 s = seeds.Load(int3(pos.xy, 0)).xy;
        if (s.x > -0.5e9) {
            float d = length(s - (floor(pos.xy) + 0.5));
            float inner = outer_width * (1.0 - saturate(outer_softness));
            float t = saturate((d - inner) / max(outer_width - inner, 1e-3));
            float p = 1.0 - t * t * (3.0 - 2.0 * t);
            float under = 1.0 - saturate(c.a);
            c = float4(c.rgb + outer_color * (outer_intensity * p) * under, c.a + p * saturate(outer_intensity) * under);
        }
    }
    bool glow = bloom_intensity > 0.0 || glint_intensity > 0.0 || outer_intensity > 0.0;
    if (glow) {
        // core の apply_glow / bloom_composite と同じ: にじみと筋を足し、その明るさの分だけ不透明度を上げる
        float2 uv = pos.xy / out_size;
        float3 b = float3(0.0, 0.0, 0.0);
        if (bloom_intensity > 0.0) b += bloom.SampleLevel(linear_clamp, uv, 0).rgb * bloom_intensity;
        if (glint_intensity > 0.0) b += glint.SampleLevel(linear_clamp, uv, 0).rgb * glint_intensity;
        float g = saturate(max(b.r, max(b.g, b.b)));
        c = float4(c.rgb + b, c.a + g * (1.0 - c.a));
    }
    if (c.a <= 0.0) return float4(0, 0, 0, 0);
    float3 rgb = max(c.rgb / c.a, 0.0);
    rgb = tonemap ? aces(rgb) : saturate(rgb);
    rgb = pow(rgb, gamma);
    float4 o = float4(rgb * c.a, c.a);
    if (glow) {
        // にじみの薄い所が 8 ビットで段 (輪) にならないよう、1/255 未満の揺らぎを足す (12/08 実機画像で輪が見えた)
        float n = dither(pos.xy) / 255.0;
        o.a = saturate(o.a + n);
        o.rgb = min(max(o.rgb + n, 0.0), o.a);  // 乗算済みα: 色は不透明度を超えない
    }
    return o;
}
