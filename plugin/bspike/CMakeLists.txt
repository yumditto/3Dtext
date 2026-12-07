# フェーズB1: B方式 (自前 D3D11 描画) の検証用メディアオブジェクト
# 字形の取得は text3d.auf2 と同じ DirectWrite の実装を使う

# シェーダ (.hlsl) は検証用なので実行時に D3DCompile でコンパイルする。
# ソースを C++ の文字列として埋め込むヘッダを構成時に作る (.hlsl を変えたら再構成される)。
# 文法は CI の Windows ジョブで fxc にかけて確かめる (.github/workflows/ci.yml)
set(_bspike_shaders scene post)
set(_bspike_shader_header ${CMAKE_CURRENT_BINARY_DIR}/generated/bspike_shaders.hpp)
set(_content "#pragma once\n// 自動生成 (plugin/bspike/CMakeLists.txt)。編集しないこと\nnamespace text3d::win::shaders {\n")
foreach(_name IN LISTS _bspike_shaders)
  set(_src ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_name}.hlsl)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_src})
  file(READ ${_src} _hlsl)
  string(APPEND _content "inline constexpr char k_${_name}[] = R\"HLSL(${_hlsl})HLSL\";\n")
endforeach()
string(APPEND _content "}  // namespace text3d::win::shaders\n")
file(CONFIGURE OUTPUT ${_bspike_shader_header} CONTENT "${_content}" @ONLY)

text3d_add_auf2(text3d_bspike
  text3d_bspike.cpp
  d3d_renderer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../text3d/dwrite_glyph_source.cpp
)
target_include_directories(text3d_bspike PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
# d3dcompiler_47.dll は Windows 10 以降に標準で入っている
target_link_libraries(text3d_bspike PRIVATE d3d11 d3dcompiler dwrite)
