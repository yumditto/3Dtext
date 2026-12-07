# 3Dtext

AviUtl ExEdit2 (AviUtl2) 向けの 3D テキスト拡張機能です。
フォントのアウトラインを押し出し・ベベルした立体文字を、ネイティブ処理で軽く描くことを目指しています。

現在は **フェーズ0 (描画方式の検証)** の段階です。

## 構成

```
core/                 Windows 非依存の純粋 C++20 ライブラリ (text3d_core)。Linux でも単体テストする
plugin/               AviUtl2 プラグイン層 (Windows 専用)。ロジックは持たせない
  common/             SDK ヘッダを正しい順で include するラッパー
  spike/              フェーズ0 の検証用メディアオブジェクト text3d_spike.auf2
tests/                core の単体テスト (doctest)
third_party/
  aviutl2_sdk_mirror/ AviUtl2 SDK (submodule、2026/12/6 版に固定)
  doctest/            doctest v2.5.3 (単一ヘッダ)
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

`build\plugin\spike\Release\text3d_spike.auf2` ができます。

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

### CMake オプション

| オプション | 既定 | 内容 |
|---|---|---|
| `TEXT3D_BUILD_TESTS` | ON | コアの単体テストをビルドする |
| `TEXT3D_BUILD_PLUGINS` | Windows のみ ON | `.auf2` をビルドする |
| `TEXT3D_WARNINGS_AS_ERRORS` | OFF | 警告をエラーにする (CI では ON) |

## SDK の更新

SDK はほぼ毎週更新され、構造体メンバの追加や関数の差し替えがあります。
submodule を上げるときは `third_party/aviutl2_sdk_mirror/CHANGELOG.md` の差分を読み、
ビルドとテストが通ることを確認してからコミットしてください。

## フェーズ0 の検証

[docs/phase0-spike.md](docs/phase0-spike.md) の手順で、本体の `draw_poly` の深度テスト・
カメラ連動・光源の挙動を確かめます。

## ライセンス

同梱のサードパーティ: AviUtl ExEdit2 Plugin SDK (MIT, ＫＥＮくん)、doctest (MIT)。
