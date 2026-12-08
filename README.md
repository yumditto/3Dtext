# 3Dtext

AviUtl ExEdit2 (AviUtl2) 向けの 3D テキスト拡張機能です。
フォントのアウトラインを押し出し・ベベルした立体文字を、ネイティブ処理で軽く描くことを目指しています。

現在は **フェーズB3 (複数の縁取り)** の段階です。
B方式の本番プラグイン `text3d_b.aux2` に、メディアオブジェクト「3Dテキスト（質感）」と、
マウスで向きを変えられる「3Dテキスト エディタ」ウィンドウが入っています。
「3Dテキスト（質感）」には、遊技文字のような縁取りを最大 4 本 (1 本ずつ質感・色・太さ・奥ずらしなど) 付けられ、
文字ごとの登場・退場アニメーション (単位・順番・重なり・カーブ + 位置・回転・拡大率) も内蔵しています。
A方式 (本体の `draw_poly` で描く `text3d.auf2`) はフェーズA2 (ベベルと面ごとの色) までで区切り、
金属の映り込みなどの質感は B方式 (自前 D3D11 描画) で作ります。

## 構成

```
core/                 Windows 非依存の純粋 C++20 ライブラリ (text3d_core)。Linux でも単体テストする
plugin/               AviUtl2 プラグイン層 (Windows 専用)。ロジックは持たせない
  common/             SDK ヘッダを正しい順で include するラッパー
  text3d/             3Dテキストのメディアオブジェクト text3d.auf2 (DirectWrite で字形を取得)
  spike/              フェーズ0 の検証用メディアオブジェクト text3d_spike.auf2
  bcommon/            B方式の共通部品 (自前 D3D11 レンダラ、シェーダ shaders/*.hlsl、文字メッシュの GPU 頂点化)
  bspike/             フェーズB1 の検証用メディアオブジェクト text3d_bspike.auf2
  editor_spike/       フェーズB1.5 の検証用汎用プラグイン text3d_editor_spike.aux2 (3D編集ウィンドウ + メディアオブジェクト)
  text3d_b/           B方式の本番プラグイン text3d_b.aux2 (メディアオブジェクト「3Dテキスト（質感）」+ 3Dテキスト エディタ)
tests/                core の単体テスト (doctest)
tools/preview/        CPU 試し描きツール (Linux 用。FreeType で字形を読み、core の式で金属の質感を画像にする)
third_party/
  aviutl2_sdk_mirror/ AviUtl2 SDK (submodule、2026/12/6 版に固定)
  doctest/            doctest v2.5.3 (単一ヘッダ)
  libtess2/           libtess2 (三角形分割、コミット 8dbd648 を同梱)
  clipper2/           Clipper2 2.0.1 (輪郭のオフセット、ベベルの段の輪郭に使う)
docs/                 検証手順など
```

ルール: `core/` では `<windows.h>` や SDK ヘッダを include しません (CI で検査しています)。

## ビルド

submodule を含めて取得します。

```sh
git clone --recursive https://github.com/yumditto/3Dtext.git
# 取得済みなら: git submodule update --init
```

### Windows (プラグイン + テスト)

Visual Studio 2022 と CMake 3.21 以上。

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```

`build\plugin\text3d_b\Release\text3d_b.aux2` (B方式の本体)、`build\plugin\text3d\Release\text3d.auf2` (A方式)、`build\plugin\spike\Release\text3d_spike.auf2` と
`build\plugin\bspike\Release\text3d_bspike.auf2`・`build\plugin\editor_spike\Release\text3d_editor_spike.aux2` (検証用) ができます。

### Linux (コアのテストのみ)

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
```

MinGW-w64 があれば、Linux からプラグインのコンパイル確認もできます
(配布物は MSVC でビルドします)。

```sh
cmake -S . -B build-mingw -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake -DTEXT3D_BUILD_TESTS=OFF
cmake --build build-mingw
```

### CPU 試し描き (Linux)

GPU や本体なしで質感の見え方を確かめるためのツールです。シェーダと同じ式 (core の `shade_surface`) で描きます。

```sh
sudo apt-get install libfreetype-dev
cmake -S . -B build -G Ninja -DTEXT3D_BUILD_TOOLS=ON
cmake --build build
./build/tools/preview/text3d_preview --text 大当り --font /usr/share/fonts/opentype/ipafont-gothic/ipag.ttf \
    --embolden 10 --size 260 --front gold --bevel silver --side gold --out sample.ppm
```

質感の名前: `gold` `silver` `copper` `chrome` `red` `blue` `green` `pinkgold` `white` `black`。

縁取りは `--border 太さ,奥ずらし,質感[,色 RRGGBB[,ベベル[,厚み[,発光]]]]` を内側から順に並べます (最大 4 本)。
角の形は `--border-join round|miter|square`。
ブルームは `--bloom 強さ,しきい値,広がり(0〜1)`。
シャインは `--shine 強さ,位置(0〜1)[,角度[,幅[,ぼかし[,色]]]]` と `--shine-target text|all|every`。
グリントは `--glint 強さ[,しきい値[,本数[,角度[,長さ]]]]`。
文字アニメは `--progress 0〜1` で有効になり、`--anim-from x,y,z,rx,ry,rz,拡大率` `--anim-opacity 0〜1` `--anim-pivot x,y,z` `--anim-unit` `--anim-order` `--anim-easing` `--anim-overlap` で指定します。

```sh
./build/tools/preview/text3d_preview --text 激熱 --embolden 10 --material gold \
    --border 10,3,black --border 8,3,silver,b040ff,2 --border 7,3,green,,2 --border 6,3,black --out borders.ppm
```

### CMake オプション

| オプション | 既定 | 内容 |
|---|---|---|
| `TEXT3D_BUILD_TESTS` | ON | コアの単体テストをビルドする |
| `TEXT3D_BUILD_PLUGINS` | Windows のみ ON | `.auf2` をビルドする |
| `TEXT3D_BUILD_TOOLS` | OFF | 開発用ツール (CPU 試し描き) をビルドする。FreeType が必要 |
| `TEXT3D_WARNINGS_AS_ERRORS` | OFF | 警告をエラーにする (CI では ON) |

## SDK の更新

SDK はほぼ毎週更新され、構造体メンバの追加や関数の差し替えがあります。
submodule を上げるときは `third_party/aviutl2_sdk_mirror/CHANGELOG.md` の差分を読み、
ビルドとテストが通ることを確認してからコミットしてください。

## core の処理の流れ

```
文字列 ─ layout (改行・字間・揃え) ─┐
フォント (plugin: DirectWrite) ─ outline (曲線の平坦化) ─ tessellate (重なり解消・三角形分割)
   ─ bevel (段ごとの輪郭を Clipper2 で作り、帯を三角形分割) ─ extrude (押し出し + ベベル、頂点に面の種類 FaceId)
   ─ border (全文字の輪郭を合わせて外へ広げ、縁取りごとに押し出す。FaceId::layer = 縁取りの番号)
   ─ text_animator (文字・単語・行ごとの重みから、文字ごとの位置・回転・拡大を頂点にかける)
   └→ render_order (カメラなし用の並べ替え) → material (面ごとの色) → draw_poly   … A方式
   └→ GPU 頂点 (面の種類つき) → 自前 D3D11 (environment の映り込み + pbr の質感 = lighting) … B方式
```

B方式の明るさの式は core の `lighting` (`shade_surface`) が基準で、シェーダ
(`plugin/bcommon/shaders/scene.hlsl`) はそれを写したものです。環境マップは core の `environment` で
作ってぼかし (粗さごとのミップ)、GPU には半精度 (`half`) で渡します。

文字ごとの 2D の処理 (tessellate・bevel) は同じ文字で1回だけ行います。色はメッシュに焼き込まず
描く直前に付けるので、色を変えてもメッシュは作り直しません。

## 実機確認

- フェーズ1: [docs/phase1-extrude.md](docs/phase1-extrude.md)
- フェーズA2 (ベベル・面ごとの色): [docs/phaseA2-bevel.md](docs/phaseA2-bevel.md)
- フェーズB1 (B方式の検証 #9〜#13): [docs/phaseB1-spike.md](docs/phaseB1-spike.md)
- フェーズB1.5 (3D編集ウィンドウの検証 #14〜#18): [docs/phaseB1_5-editor-window.md](docs/phaseB1_5-editor-window.md)
- フェーズB2a (金属の質感): [docs/phaseB2a-material.md](docs/phaseB2a-material.md)
- フェーズB2b (本番プラグイン `text3d_b.aux2`): [docs/phaseB2b-plugin.md](docs/phaseB2b-plugin.md)
- フェーズB3 (複数の縁取り): [docs/phaseB3-borders.md](docs/phaseB3-borders.md)
- 文字アニメ (内蔵): [docs/text-animation.md](docs/text-animation.md)
- フェーズB4a (発光する縁取り・ブルーム): [docs/phaseB4a-glow-bloom.md](docs/phaseB4a-glow-bloom.md)
- フェーズB4b (シャイン): [docs/phaseB4b-shine.md](docs/phaseB4b-shine.md)
- フェーズB4c (グリント): [docs/phaseB4c-glint.md](docs/phaseB4c-glint.md)
- フェーズB4d (ベベルの種類): [docs/phaseB4d-bevel-profiles.md](docs/phaseB4d-bevel-profiles.md) (光走査 B4d・B4e は v0.21.0 で削除)
- フェーズB4f (クリスタルの質感): [docs/phaseB4f-crystal.md](docs/phaseB4f-crystal.md)
- フェーズB4h (傷や模様): [docs/phaseB4h-surface-patterns.md](docs/phaseB4h-surface-patterns.md)
- フェーズB4i (ベベルの精度・質感の統合・多色グラデーション): [docs/phaseB4i-bevel-quality-gradient.md](docs/phaseB4i-bevel-quality-gradient.md)
- フェーズB4j (虹色の映り込み): [docs/phaseB4j-iridescence.md](docs/phaseB4j-iridescence.md)
- フェーズB4k (映り込みの環境の切り替え): [docs/phaseB4k-environment.md](docs/phaseB4k-environment.md)
- フェーズB4l (文字本体の発光): [docs/phaseB4l-text-glow.md](docs/phaseB4l-text-glow.md)
- フェーズB4m (質感プリセットの保存・読み込み): [docs/phaseB4m-presets.md](docs/phaseB4m-presets.md)
- フェーズB5a (文字の影): [docs/phaseB5a-drop-shadow.md](docs/phaseB5a-drop-shadow.md)
- フェーズB5b (すき間の陰り): [docs/phaseB5b-ambient-occlusion.md](docs/phaseB5b-ambient-occlusion.md)
- フェーズB5c (高品質の縮小): [docs/phaseB5c-supersample.md](docs/phaseB5c-supersample.md)
- フェーズB5d (被写界深度): [docs/phaseB5d-depth-of-field.md](docs/phaseB5d-depth-of-field.md)
- フェーズB6a (側面の溝): [docs/phaseB6a-side-grooves.md](docs/phaseB6a-side-grooves.md)
- フェーズB6b (文字ごとの質感): [docs/phaseB6b-letter-materials.md](docs/phaseB6b-letter-materials.md)

## フェーズ0 の検証

[docs/phase0-spike.md](docs/phase0-spike.md) の手順で、本体の `draw_poly` の深度テスト・
カメラ連動・光源の挙動を確かめます。

## ライセンス

同梱のサードパーティ: AviUtl ExEdit2 Plugin SDK (MIT, ＫＥＮくん)、doctest (MIT)、
libtess2 (SGI Free Software License B v2.0、`third_party/libtess2/LICENSE.txt`)、
Clipper2 (Boost Software License 1.0、`third_party/clipper2/LICENSE`)。
