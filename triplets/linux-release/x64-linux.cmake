# Linux x64 public release용 x64-linux overlay.
# vcpkg 기본 x64-linux와 linkage는 같고, port source의 __FILE__ 등에 남는 build machine 경로를
# `vcpkg/...`로 바꿔 release binary에 개발자 home 경로가 들어가지 않게 한다.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Linux)

if(DEFINED VCPKG_ROOT_DIR AND NOT VCPKG_ROOT_DIR STREQUAL "")
    set(VCPKG_C_FLAGS "-ffile-prefix-map=${VCPKG_ROOT_DIR}=vcpkg")
    set(VCPKG_CXX_FLAGS "-ffile-prefix-map=${VCPKG_ROOT_DIR}=vcpkg")
endif()
