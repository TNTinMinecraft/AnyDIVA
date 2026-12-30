# 显式传入三个源码目录，避免 bgfx.cmake 自己再从 Git 获取一份。
FetchContent_MakeAvailable(engine bx bimg bgfx)
set(BX_DIR "${bx_SOURCE_DIR}")
set(BIMG_DIR "${bimg_SOURCE_DIR}")
set(BGFX_DIR "${bgfx_SOURCE_DIR}")
