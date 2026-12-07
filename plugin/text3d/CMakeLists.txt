# フェーズ1: 押し出し 3D テキストのメディアオブジェクト
text3d_add_auf2(text3d
  text3d_plugin.cpp
  dwrite_glyph_source.cpp
)
target_link_libraries(text3d PRIVATE dwrite)
