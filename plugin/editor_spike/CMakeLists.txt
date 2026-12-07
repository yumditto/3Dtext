# フェーズB1.5: 3D編集ウィンドウの検証用プラグイン (.aux2 = 汎用プラグイン)
# メディアオブジェクト (register_filter_plugin) とウィンドウ (register_window_client) を 1 つの DLL で登録する
text3d_add_aux2(text3d_editor_spike text3d_editor_spike.cpp)
target_link_libraries(text3d_editor_spike PRIVATE text3d_bcommon)
