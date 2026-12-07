cmake_minimum_required(VERSION 3.21)
project(text3d VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 本体へ配布するDLLがVC++再頒布パッケージに依存しないよう、MSVCでは静的ランタイムにする
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(TEXT3D_BUILD_TESTS "コアの単体テストをビルドする" ${PROJECT_IS_TOP_LEVEL})
option(TEXT3D_BUILD_TOOLS "開発用ツール (CPU 試し描き。FreeType が必要) をビルドする" OFF)
option(TEXT3D_WARNINGS_AS_ERRORS "警告をエラーとして扱う (CI用)" OFF)
if(WIN32)
  set(_text3d_plugins_default ON)
else()
  set(_text3d_plugins_default OFF)
endif()
option(TEXT3D_BUILD_PLUGINS "AviUtl2 プラグイン (.auf2) をビルドする (Windows / MinGW クロスのみ)" ${_text3d_plugins_default})

include(cmake/CompileOptions.cmake)

add_subdirectory(third_party/libtess2)
add_subdirectory(third_party/clipper2)
add_subdirectory(core)

if(TEXT3D_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(TEXT3D_BUILD_TOOLS)
  add_subdirectory(tools/preview)
endif()

if(TEXT3D_BUILD_PLUGINS)
  if(NOT WIN32)
    message(FATAL_ERROR "TEXT3D_BUILD_PLUGINS は Windows ターゲットでのみ有効です")
  endif()
  add_subdirectory(plugin)
endif()
