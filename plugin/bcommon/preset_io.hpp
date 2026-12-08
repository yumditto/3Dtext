#pragma once
// 質感プリセットのファイルを置く場所・選ぶダイアログ・読み書き (B方式の共通部品、Windows)
// ファイルの中身の形式は core の preset_file.hpp
#include <windows.h>

#include <string>
#include <string_view>

namespace text3d::win {

std::string to_utf8(std::wstring_view s);
std::wstring from_utf8(std::string_view s);

// プリセットの既定の置き場所 (このプラグインの DLL と同じフォルダの text3d_presets)。なければ作る。作れなければ空
std::wstring preset_folder();

// 保存先・読み込み元を選ぶ (拡張子 .t3dpreset)。取り消したら false
bool choose_preset_to_save(HWND owner, std::wstring& path);
bool choose_preset_to_open(HWND owner, std::wstring& path);

bool write_file_bytes(const std::wstring& path, std::string_view bytes);
bool read_file_bytes(const std::wstring& path, std::string& bytes);  // 16 MB まで

}  // namespace text3d::win
