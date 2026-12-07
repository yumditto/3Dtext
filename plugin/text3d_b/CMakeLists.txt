# フェーズB2b: B方式の本番プラグイン (.aux2 = 汎用プラグイン)
# メディアオブジェクト「3Dテキスト（質感）」とウィンドウ「3Dテキスト エディタ」を 1 つの DLL で登録する
text3d_add_aux2(text3d_b text3d_b.cpp)
target_link_libraries(text3d_b PRIVATE text3d_bcommon)
