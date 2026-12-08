# B方式 (自前 D3D11 描画) の共通部品: レンダラ・シェーダ・文字メッシュの GPU 頂点化
# 検証用の text3d_bspike.auf2 と text3d_editor_spike.aux2 から使う

# シェーダ (.hlsl) は実行時に D3DCompile でコンパイルする (検証段階)。
# ソースを C++ の文字列として埋め込むヘッダを構成時に作る (.hlsl を変えたら再構成される)。
# 文法は CI の Windows ジョブで fxc にかけて確かめる (.github/workflows/ci.yml)
set(_shaders scene post bloom)
set(_shader_header ${CMAKE_CURRENT_BINARY_DIR}/generated/bspike_shaders.hpp)
set(_content "#pragma once\n// 自動生成 (plugin/bcommon/CMakeLists.txt)。編集しないこと\nnamespace text3d::win::shaders {\n")
foreach(_name IN LISTS _shaders)
  set(_src ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_name}.hlsl)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_src})
  file(READ ${_src} _hlsl)
  string(APPEND _content "inline constexpr char k_${_name}[] = R\"HLSL(${_hlsl})HLSL\";\n")
endforeach()
string(APPEND _content "}  // namespace text3d::win::shaders\n")
file(CONFIGURE OUTPUT ${_shader_header} CONTENT "${_content}" @ONLY)

add_library(text3d_bcommon STATIC
  d3d_renderer.cpp
  gpu_text_mesh.cpp
  material_items.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../text3d/dwrite_glyph_source.cpp
)
target_include_directories(text3d_bcommon
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
  PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
# d3dcompiler_47.dll は Windows 10 以降に標準で入っている
target_link_libraries(text3d_bcommon PUBLIC aviutl2_sdk text3d::core d3d11 d3dcompiler dwrite)
text3d_configure_target(text3d_bcommon)
