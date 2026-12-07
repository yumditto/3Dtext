# フェーズB1: B方式 (自前 D3D11 描画) の検証用メディアオブジェクト
text3d_add_auf2(text3d_bspike text3d_bspike.cpp)
target_link_libraries(text3d_bspike PRIVATE text3d_bcommon)
