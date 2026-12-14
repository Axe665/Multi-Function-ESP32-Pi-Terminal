# 仓库内的 aarch64 交叉工具链入口：clang + lld 路线（与 toolchain-aarch64.cmake 并存）。
#
# 为什么需要单独一份：
#   目标机是 Debian 12，libstdc++ 是 GCC 12（libstdc++.so.6.0.30）。
#   宿主若只有较新的 GCC（实测 Ubuntu 24.04 系只有 aarch64-linux-gnu-g++ 16.2.0），
#   GCC 16 编出的对象会引用 GCC 14+ 才有的符号（典型：__cxa_call_terminate），
#   链接到目标 libstdc++ 时必然 undefined reference。这不是缺包，是 ABI 错配。
#   clang 走 sysroot 自带的 c++/12 头与 libstdc++，产物 ABI 与目标机一致。
#
# 用法（与 GCC 路线相同的两个环境变量）：
#
#   export ORPI_SYSROOT=/path/to/pi-sysroot        # Debian 12 aarch64
#   export ORPI_QT_PREFIX=/path/to/qt653-arm64     # Qt 6.5.3 aarch64
#   cmake --preset aarch64-clang
#
# 注意：不要 `source pi_terminal/scripts/env.sh`。它会把手上的宿主 Qt 塞进
# CMAKE_PREFIX_PATH 的最前面，交叉配置会先找到 x86_64 的 Qt6。
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

find_program(ORPI_CLANG NAMES clang REQUIRED)
find_program(ORPI_CLANGXX NAMES clang++ REQUIRED)
find_program(ORPI_LLD NAMES ld.lld)
find_program(ORPI_LLVM_AR NAMES llvm-ar)
find_program(ORPI_LLVM_RANLIB NAMES llvm-ranlib)

set(CMAKE_C_COMPILER   "${ORPI_CLANG}"   CACHE FILEPATH "")
set(CMAKE_CXX_COMPILER "${ORPI_CLANGXX}" CACHE FILEPATH "")
if(ORPI_LLVM_AR)
    set(CMAKE_CXX_COMPILER_AR     "${ORPI_LLVM_AR}"     CACHE FILEPATH "")
endif()
if(ORPI_LLVM_RANLIB)
    set(CMAKE_CXX_COMPILER_RANLIB "${ORPI_LLVM_RANLIB}" CACHE FILEPATH "")
endif()

if(NOT DEFINED ENV{ORPI_SYSROOT})
    message(FATAL_ERROR "ORPI_SYSROOT 未导出：clang 交叉必须先指定目标 sysroot")
endif()
set(_ORPI_SYSROOT "$ENV{ORPI_SYSROOT}")

set(CMAKE_SYSROOT "${_ORPI_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH "${_ORPI_SYSROOT}")
if(DEFINED ENV{ORPI_QT_PREFIX})
    list(APPEND CMAKE_FIND_ROOT_PATH "$ENV{ORPI_QT_PREFIX}")
    set(CMAKE_PREFIX_PATH "$ENV{ORPI_QT_PREFIX}" CACHE PATH "")
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# 目标三架构头目录（Debian multiarch）：只给 --sysroot 时，<bits/*.h> 会落到宿主
# /usr/aarch64-linux-gnu/include（glibc 2.42），与 sysroot 的 2.36 头混用会直接编译失败。
# c++ 头必须用 sysroot 里的 c++/12（GCC 16 的 c++/16 头会引用新 libstdc++ 符号）。
#
# 注意：这里必须用 string(CONCAT)，不能用 set(VAR a b c)——后者会生成 CMake 列表
# （元素间插分号），拼进链接命令行时分号被当成命令分隔符，clang 会报 no input files。
string(CONCAT _ORPI_COMMON_FLAGS
    "--target=aarch64-linux-gnu --sysroot=${_ORPI_SYSROOT}")
string(CONCAT CMAKE_C_FLAGS_INIT
    "${_ORPI_COMMON_FLAGS}"
    " -isystem ${_ORPI_SYSROOT}/usr/include/aarch64-linux-gnu")
string(CONCAT CMAKE_CXX_FLAGS_INIT
    "${_ORPI_COMMON_FLAGS} -nostdinc++"
    " -isystem ${_ORPI_SYSROOT}/usr/include/c++/12"
    " -isystem ${_ORPI_SYSROOT}/usr/include/aarch64-linux-gnu/c++/12"
    " -isystem ${_ORPI_SYSROOT}/usr/include/aarch64-linux-gnu")

# 链接：-L 只影响 -l 搜索，不参与 NEEDED 依赖解析；libEGL.so 这类间接依赖
# libGLdispatch.so.0 时必须用 -rpath-link，否则 Qt 的 HAVE_EGL/HAVE_GLESv2
# try_compile 会失败并把 Qt6Gui 判成 NOT FOUND。
string(CONCAT _ORPI_LINK_FLAGS
    "${_ORPI_COMMON_FLAGS} -fuse-ld=lld"
    " -L${_ORPI_SYSROOT}/usr/lib/aarch64-linux-gnu -L${_ORPI_SYSROOT}/lib/aarch64-linux-gnu"
    " -Wl,-rpath-link,${_ORPI_SYSROOT}/usr/lib/aarch64-linux-gnu"
    " -Wl,-rpath-link,${_ORPI_SYSROOT}/lib/aarch64-linux-gnu")
foreach(_kind EXE SHARED MODULE)
    string(APPEND CMAKE_${_kind}_LINKER_FLAGS_INIT " ${_ORPI_LINK_FLAGS}")
endforeach()

# pkg-config 也必须钉在 sysroot：否则 pkg_check_modules(libvlc) 会返回宿主的
# /usr/lib/x86_64-linux-gnu/libvlc.so，绕开 CMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY，
# 链接期直接拿错架构。
if(DEFINED ENV{ORPI_PKG_CONFIG_LIBDIR})
    set(ENV{PKG_CONFIG_LIBDIR} "$ENV{ORPI_PKG_CONFIG_LIBDIR}")
elseif(EXISTS "${_ORPI_SYSROOT}/usr/lib/pkgconfig")
    set(ENV{PKG_CONFIG_LIBDIR}
        "${_ORPI_SYSROOT}/usr/lib/pkgconfig:${_ORPI_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:${_ORPI_SYSROOT}/usr/share/pkgconfig")
    set(ENV{PKG_CONFIG_SYSROOT_DIR} "${_ORPI_SYSROOT}")
endif()

# 与 GCC 路线一致：允许宿主 Qt 的 moc/rcc/uic（交叉 Qt 的 host tools 可能在别处）。
if(DEFINED ENV{ORPI_HOST_QT})
    set(QT_HOST_PATH "$ENV{ORPI_HOST_QT}" CACHE PATH "")
endif()
