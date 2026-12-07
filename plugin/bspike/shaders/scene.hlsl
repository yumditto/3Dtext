// B方式検証: メッシュを描くシェーダ (vsmain / psmain, シェーダモデル 5.0)
//
// 座標は core と同じ x右/y下/z奥 (ワールド = 3Dテキストのオブジェクト座標)。「上」は -y。
// 色の計算はリニアで行い、最後の変換パス (post.hlsl) でトーンマップとガンマをかける。
cbuffer Scene : register(b0) {
    row_major float4x4 world_view_proj;
    row_major float4x4 world;
    float3 eye_pos;      float exposure;
    float3 base_color;   float metallic;
    float3 f0;           float roughness;
    float env_rotation;  float env_intensity; uint view_mode; float key_light;
};

struct VSIn {
    float3 pos  : POSITION;
    float3 nrm  : NORMAL;
    uint   face : FACEID;
};

struct VSOut {
    float4 pos  : SV_Position;
    float3 wpos : WORLDPOS;
    float3 nrm  : NORMAL;
    nointerpolation uint face : FACEID;
};

VSOut vsmain(VSIn i) {
    VSOut o;
    o.pos  = mul(world_view_proj, float4(i.pos, 1.0));
    o.wpos = mul(world, float4(i.pos, 1.0)).xyz;
    o.nrm  = mul((float3x3)world, i.nrm);
    o.face = i.face;
    return o;
}

static const float PI = 3.14159265;

// 長方形のソフトボックス: 方位角 az と高さ up (どちらもラジアン・-1〜1) の範囲を、ぼかし w で切り抜く
float soft_rect(float az, float up, float az0, float az1, float up0, float up1, float w) {
    return smoothstep(az0 - w, az0 + w, az) * (1.0 - smoothstep(az1 - w, az1 + w, az)) *
           smoothstep(up0 - w, up0 + w, up) * (1.0 - smoothstep(up1 - w, up1 + w, up));
}

// 手続き的な撮影スタジオ風の環境 (HDR)。d はワールドの向き。rough が大きいほど光の縁をぼかす
float3 studio_env(float3 d, float rough) {
    float s = sin(env_rotation), c = cos(env_rotation);
    d = normalize(float3(c * d.x + s * d.z, d.y, -s * d.x + c * d.z));
    float up = -d.y;                    // +1 = 真上
    float az = atan2(d.x, -d.z) / PI;   // 0 = 視点の方向 (カメラの後ろ)、±1 = 奥
    float w = lerp(0.02, 0.45, saturate(rough));

    // 床は暗く、地平線はやや明るく、空は暗い青灰
    float3 col = lerp(float3(0.02, 0.02, 0.025), float3(0.22, 0.22, 0.24), smoothstep(-0.35, 0.02, up));
    col = lerp(col, float3(0.05, 0.06, 0.08), smoothstep(0.05, 0.7, up));

    // 視点の後ろの大きなグラデーション板: 前面に「上が明るく、地平線で暗く、下で少し戻る」映り込みを作る
    float front = soft_rect(az, up, -0.45, 0.45, -0.9, 0.95, w + 0.05);
    float grad = 2.2 * smoothstep(0.0, 0.45, up) + 0.35 * (1.0 - smoothstep(-0.6, -0.05, up));
    col += front * grad * float3(1.0, 0.98, 0.95);

    // 真上の大きなソフトボックス
    col += 5.0 * smoothstep(0.72 - w, 0.72 + w, up) * float3(1.0, 1.0, 1.0);
    // 左右の縦長ストリップライト (側面とベベルに鋭い線を入れる)
    col += 7.0 * soft_rect(az, up, -0.62, -0.52, -0.2, 0.75, w);
    col += 7.0 * soft_rect(az, up, 0.52, 0.62, -0.2, 0.75, w);
    // 奥の弱い逆光
    col += 1.5 * soft_rect(abs(az), up, 0.85, 1.1, 0.0, 0.5, w + 0.1) * float3(0.9, 0.95, 1.0);
    return col * env_intensity;
}

float3 face_debug_color(uint face) {
    uint group = face & 0xff;
    uint seg = (face >> 8) & 0xff;
    float3 c[5] = { float3(1, 1, 1), float3(1, 0.6, 0.1), float3(0.2, 0.5, 1), float3(0.2, 0.9, 0.3), float3(0.8, 0.2, 0.8) };
    float shade = 1.0 - 0.08 * (seg % 4);
    return c[min(group, 4u)] * shade;
}

float4 psmain(VSOut i) : SV_Target {
    float3 N = normalize(i.nrm);
    float3 V = normalize(eye_pos - i.wpos);
    if (dot(N, V) < 0.0) N = -N;  // 裏面カリングを切ったとき用 (両面)

    if (view_mode == 1) return float4(N * 0.5 + 0.5, 1.0);          // 法線 (検証用)
    if (view_mode == 2) return float4(face_debug_color(i.face), 1.0);  // 面の種類 (検証用)

    float NdV = saturate(dot(N, V));
    float3 R = reflect(-V, N);
    float rough = saturate(roughness);

    // 映り込み (環境) + フレネル (Schlick、粗いほど縁の反射を弱める)
    float3 F = f0 + (max(float3(1.0 - rough, 1.0 - rough, 1.0 - rough), f0) - f0) * pow(1.0 - NdV, 5.0);
    float3 spec = studio_env(R, rough) * F;

    // キーライト (左上手前) の GGX ハイライト。金属のキラッとした点を作る
    float3 L = normalize(float3(-0.45, -0.8, -0.55));
    float3 H = normalize(L + V);
    float NdL = saturate(dot(N, L));
    float NdH = saturate(dot(N, H));
    float a = max(rough * rough, 0.002);
    float a2 = a * a;
    float dd = NdH * NdH * (a2 - 1.0) + 1.0;
    float D = a2 / (PI * dd * dd);
    spec += F * min(D, 200.0) * NdL * key_light;

    // 拡散 (非金属のみ)。環境を強くぼかした値で近似
    float3 diff = base_color * (1.0 - metallic) * (studio_env(N, 1.0) * 0.6 + NdL * key_light * 0.5);
    return float4((diff + spec) * exposure, 1.0);
}
