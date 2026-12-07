# AviUtl2 プラグイン層 (Windows 専用)。ロジックは text3d_core に置き、ここは薄く保つ

set(TEXT3D_SDK_INCLUDE_DIR ${PROJECT_SOURCE_DIR}/third_party/aviutl2_sdk_mirror/include/aviutl2_sdk)
if(NOT EXISTS ${TEXT3D_SDK_INCLUDE_DIR}/filter2.h)
  message(FATAL_ERROR "AviUtl2 SDK が見つかりません。'git submodule update --init' を実行してください")
endif()

add_library(aviutl2_sdk INTERFACE)
target_include_directories(aviutl2_sdk SYSTEM INTERFACE ${TEXT3D_SDK_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_compile_definitions(aviutl2_sdk INTERFACE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

# プラグイン DLL を作る (suffix: .auf2 = フィルタプラグイン, .aux2 = 汎用プラグイン)
function(text3d_add_plugin target suffix)
  add_library(${target} SHARED ${ARGN})
  set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ${suffix})
  target_link_libraries(${target} PRIVATE aviutl2_sdk text3d::core)
  text3d_configure_target(${target})
  if(MINGW)
    # MinGW ランタイム DLL に依存しないよう静的リンク (コンパイル確認用。配布物は MSVC でビルド)
    target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
  endif()
endfunction()

function(text3d_add_auf2 target)
  text3d_add_plugin(${target} ".auf2" ${ARGN})
endfunction()

function(text3d_add_aux2 target)
  text3d_add_plugin(${target} ".aux2" ${ARGN})
endfunction()

add_subdirectory(spike)
add_subdirectory(bcommon)
add_subdirectory(bspike)
add_subdirectory(editor_spike)
add_subdirectory(text3d_b)
add_subdirectory(text3d)
