# text3d_core: Windows非依存の純粋C++ライブラリ
# ルール: このディレクトリでは <windows.h> や SDK ヘッダを include しない (CIで検査)
add_library(text3d_core STATIC
  src/math.cpp
  src/mesh.cpp
  src/shading.cpp
  src/spike_scene.cpp
)
add_library(text3d::core ALIAS text3d_core)
target_include_directories(text3d_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(text3d_core PUBLIC cxx_std_20)
text3d_configure_target(text3d_core)
