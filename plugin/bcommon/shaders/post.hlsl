// B方式: HDR の描画結果をトーンマップして object 画像へ書き込むシェーダ (vsmain / psmain)
// 全画面三角形 1 枚 (頂点バッファなし、Draw(3))
// 仮定: 本体の object 画像はガンマ済み (sRGB 相当) の値を期待している。検証 #12 で画素形式を見てから見直す
Texture2D<float4> src : register(t0);
Texture2D<float4> bloom : register(t1);  // ブルームのにじみ (1/2 の大きさ)。bloom_intensity > 0 のときだけ
SamplerState linear_clamp : register(s0);

cbuffer Post : register(b0) {
    uint tonemap;  // 0 = 切り捨て, 1 = ACES 近似
    float gamma;   // 出力のガンマ (1/2.2 など。1 なら変換なし)
    float bloom_intensity;
    float pad;
    float2 out_size;  // 出力の大きさ (px)
    float2 pad2;
};

float4 vsmain(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float3 aces(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// 乗算済みαのまま出力する (本体の画像は乗算済みα: SDK の VERTEX_COLOR のコメント・サンプル case 3)
float4 psmain(float4 pos : SV_Position) : SV_Target {
    float4 c = src.Load(int3(pos.xy, 0));
    if (bloom_intensity > 0.0) {
        // core の bloom_composite と同じ: 色はそのまま足し、にじみの明るさの分だけ不透明度を上げる
        float3 b = bloom.SampleLevel(linear_clamp, pos.xy / out_size, 0).rgb * bloom_intensity;
        float g = saturate(max(b.r, max(b.g, b.b)));
        c = float4(c.rgb + b, c.a + g * (1.0 - c.a));
    }
    if (c.a <= 0.0) return float4(0, 0, 0, 0);
    float3 rgb = max(c.rgb / c.a, 0.0);
    rgb = tonemap ? aces(rgb) : saturate(rgb);
    rgb = pow(rgb, gamma);
    return float4(rgb * c.a, c.a);
}
