cmake_minimum_required(VERSION 3.21)

# 目标 CPU 可参数化：Pi 3B 是 Cortex-A53（顺序小核），Pi 4 是 A72，Pi 5 是 A76。
# 只影响编译产物，不改任何源码/渲染路径。
#   -DORPI_TARGET_CPU=cortex-a72
set(ORPI_TARGET_CPU "cortex-a53" CACHE STRING "目标 CPU（cortex-a53/cortex-a72/cortex-a76/...）")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|armv8")
    add_compile_options(-mcpu=${ORPI_TARGET_CPU} -fno-semantic-interposition)
endif()

# 构建级优化开关（默认关，preset 里显式开）。
option(ORPI_ENABLE_LTO "启用 LTO（需要 gcc-ar/gcc-ranlib）" OFF)
if(ORPI_ENABLE_LTO)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()
set(ORPI_PGO_DIR "" CACHE PATH "PGO profile 目录（-fprofile-generate/use 共用）")
set(ORPI_PGO_MODE "off" CACHE STRING "PGO 模式：off|generate|use")
if(NOT ORPI_PGO_MODE STREQUAL "off")
    if(ORPI_PGO_MODE STREQUAL "generate")
        add_compile_options(-fprofile-generate=${ORPI_PGO_DIR})
        add_link_options(-fprofile-generate=${ORPI_PGO_DIR})
    elseif(ORPI_PGO_MODE STREQUAL "use")
        add_compile_options(-fprofile-use=${ORPI_PGO_DIR} -fprofile-correction)
        add_link_options(-fprofile-use=${ORPI_PGO_DIR})
    else()
        message(FATAL_ERROR "ORPI_PGO_MODE 只能是 off/generate/use")
    endif()
endif()
project(orange_pi_terminal VERSION 1.0 LANGUAGES C CXX)

# 资源与运行期模型在仓库根 resources/；本目录只放终端代码。
set(ORPI_RESOURCES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../resources")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 是否构建 Qt Quick GUI（桌面/内置应用/QML 模块）。纯 server 构建用 -DTERMINAL_BUILD_GUI=OFF。
option(TERMINAL_BUILD_GUI "构建 Qt Quick GUI（桌面与内置应用）" ON)
option(TERMINAL_BUILD_CLI "构建 mtcli 命令行工具" ON)
option(ORANGE_PI_TEST_PREINSTALLED "测试/离线演示专用：允许读取 profile.preinstalled 从宿主模块目录加载包；生产构建必须 OFF" OFF)
if(ORANGE_PI_TEST_PREINSTALLED)
    message(WARNING "ORANGE_PI_TEST_PREINSTALLED=ON：预装包旁路只用于演示/离线测试，禁止用于生产构建")
endif()
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include(CTest)
include(GNUInstallDirs)
option(TERMINAL_REPAIR_AUDIT "Enable explicit hardware screenshot regression harness" OFF)
add_library(pi_module_sdk INTERFACE)
add_library(OrangePi::ModuleSDK ALIAS pi_module_sdk)
set_target_properties(pi_module_sdk PROPERTIES EXPORT_NAME ModuleSDK)
target_include_directories(pi_module_sdk INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/modules/api> $<INSTALL_INTERFACE:include/orange-pi-terminal>)
target_compile_features(pi_module_sdk INTERFACE cxx_std_17)
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Network Concurrent StateMachine Bluetooth SerialPort DBus)
if(TERMINAL_BUILD_GUI)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Qml Quick QuickControls2 OpenGL WebEngineQuick WebEngineWidgets WebEngineCore QuickWidgets WebChannel Svg PrintSupport Multimedia TextToSpeech)
    find_package(Qt6 6.5 REQUIRED COMPONENTS ShaderTools)
endif()
# QQuickTheme 的私有接口只在带私有头的 Qt 安装里可用：官方/aqt SDK 自带，
# Debian/Ubuntu 拆成 qt6-declarative-private-dev（Qt 6.4.2 系统包默认不带）。
# 三个判定来源都要用上，缺一个就会误判：
#   1) SDK：_qt_module_has_private_headers 为 TRUE；
#   2) 目标 sysroot（Debian）：该属性缺失，但私有 target 的 include 是普通路径，
#      文件在不在可以直接判；
#   3) 本机系统 Qt（发行版未装 private-dev）：target 存在但路径不存在 → FALSE。
find_package(Qt6 6.5 QUIET COMPONENTS QuickTemplates2Private)
# 诊断开关：强制走“无私有头”的回退路径，用来隔离 Qt 6.4 上的布局问题。
if(TERMINAL_BUILD_GUI)
option(TERMINAL_DISABLE_QUICKTHEME_PRIVATE
       "Force-disable QQuickTheme private font overrides (diagnostics)" OFF)
set(TERMINAL_HAVE_QUICKTHEME_PRIVATE FALSE)
if(TARGET Qt6::QuickTemplates2Private)
    get_target_property(_terminal_has_private_headers
        Qt6::QuickTemplates2 _qt_module_has_private_headers)
    if(_terminal_has_private_headers)
        set(TERMINAL_HAVE_QUICKTHEME_PRIVATE TRUE)
    else()
        get_target_property(_terminal_private_dirs
            Qt6::QuickTemplates2Private INTERFACE_INCLUDE_DIRECTORIES)
        foreach(_terminal_private_dir IN LISTS _terminal_private_dirs)
            if(EXISTS "${_terminal_private_dir}/QtQuickTemplates2/private/qquicktheme_p.h"
               OR EXISTS "${_terminal_private_dir}/private/qquicktheme_p.h")
                set(TERMINAL_HAVE_QUICKTHEME_PRIVATE TRUE)
            endif()
        endforeach()
        unset(_terminal_private_dir)
        unset(_terminal_private_dirs)
    endif()
    unset(_terminal_has_private_headers)
endif()
if(TERMINAL_DISABLE_QUICKTHEME_PRIVATE)
    set(TERMINAL_HAVE_QUICKTHEME_PRIVATE FALSE)
    message(STATUS "QQuickTheme 私有头：被 TERMINAL_DISABLE_QUICKTHEME_PRIVATE 强制关闭")
elseif(TERMINAL_HAVE_QUICKTHEME_PRIVATE)
    message(STATUS "QQuickTheme 私有头：可用（控件字体可逐 Scope 覆盖）")
else()
endif()  # TERMINAL_BUILD_GUI（QQuickTheme 私有头）
    message(STATUS "QQuickTheme 私有头：缺失（控件字体退回样式默认，安装 qt6-declarative-private-dev 可恢复）")
endif()
# 内置依赖前缀：third_party/deps（OpenSSL / mbedTLS / SQLCipher）。
# 仓库里带了这套开发文件，别人 clone 后不用装系统开发包；不存在时回落到系统路径。
# 交叉编译时必须用目标 sysroot 的库：vendor 目录里只有 x86_64 产物，强行指向它
# 会让 aarch64 链接阶段报架构不匹配（Qt 6.4.2 目标机构建踩过）。
set(TERMINAL_VENDOR_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/deps")
if(EXISTS "${TERMINAL_VENDOR_DEPS}/include" AND NOT CMAKE_CROSSCOMPILING)
    list(APPEND CMAKE_PREFIX_PATH "${TERMINAL_VENDOR_DEPS}")
    list(APPEND CMAKE_LIBRARY_PATH "${TERMINAL_VENDOR_DEPS}/lib/x86_64-linux-gnu")
    list(APPEND CMAKE_INCLUDE_PATH "${TERMINAL_VENDOR_DEPS}/include")
    set(OPENSSL_ROOT_DIR "${TERMINAL_VENDOR_DEPS}")
    set(OPENSSL_INCLUDE_DIR "${TERMINAL_VENDOR_DEPS}/include")
    set(OPENSSL_CRYPTO_LIBRARY "${TERMINAL_VENDOR_DEPS}/lib/x86_64-linux-gnu/libcrypto.so")
    set(OPENSSL_SSL_LIBRARY "${TERMINAL_VENDOR_DEPS}/lib/x86_64-linux-gnu/libssl.so")
    set(SQLCIPHER_ROOT "${TERMINAL_VENDOR_DEPS}")
elseif(CMAKE_CROSSCOMPILING)
    message(STATUS "交叉编译：使用 ${CMAKE_SYSROOT} 内的 OpenSSL/SQLCipher/mbedTLS，不指向 vendor x86_64 产物")
endif()

# PBR AEAD（T-07）与 PIN/DB key 封装都用 OpenSSL，早期就要找到。
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
if(TERMINAL_BUILD_GUI)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vlc
                 ${CMAKE_CURRENT_BINARY_DIR}/third_party/vlc)
set(VIPER_EMBEDDED ON CACHE BOOL "Build the Viper browser engine as embedded terminal components" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../third_party/Viper-Browser
                 ${CMAKE_CURRENT_BINARY_DIR}/third_party/Viper-Browser)
endif()  # TERMINAL_BUILD_GUI（VLC/Viper）
if(BUILD_TESTING)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
endif()
add_library(terminal_protocol STATIC
    src/protocol/pibridge_protocol.cpp
    src/protocol/pibridge_protocol.h
    src/protocol/control_event.cpp
    src/protocol/control_event.h
    src/protocol/pbr_aead.cpp src/protocol/pbr_aead.h
    src/protocol/pbr_session.cpp src/protocol/pbr_session.h
    src/protocol/pbr_handshake.cpp src/protocol/pbr_handshake.h
    src/protocol/data_checksum.h)
target_include_directories(terminal_protocol PUBLIC src)
target_link_libraries(terminal_protocol PUBLIC Qt6::Core OpenSSL::Crypto)
target_compile_options(terminal_protocol PRIVATE -Wall -Wextra -Wpedantic)

# 物理槽位路由：纯 Qt Core，不依赖网络/蓝牙，便于单测。
# terminal_core 依赖它，但它不反向依赖 terminal_core。
add_library(terminal_routing STATIC
    src/core/SlotRouter.cpp src/core/SlotRouter.h)
target_include_directories(terminal_routing PUBLIC src)
target_link_libraries(terminal_routing PUBLIC Qt6::Core)
target_compile_options(terminal_routing PRIVATE -Wall -Wextra -Wpedantic)

set(TERMINAL_SECURITY_SOURCES
    # KDF 子进程客户端：把耗时计算挪出主线程（进程隔离）
    src/security/KdfClient.cpp src/security/KdfClient.h
    # D 侧：身份、信任库、UID 索引
    src/security/TrustStore.cpp src/security/TrustStore.h
    src/protocol/uid_index.cpp src/protocol/uid_index.h
    # Z 侧：用户/PIN/会话/存储/卡匹配（uid_index_key.cpp 为 uidIndexKey 的唯一实现）
    src/security/uid_index_key.cpp src/security/uid_index_key.h
    src/security/PinPolicy.cpp src/security/PinPolicy.h
    src/security/KeyWrap.cpp src/security/KeyWrap.h
    src/security/UserService.cpp src/security/UserService.h
    src/security/AuthService.cpp src/security/AuthService.h
    src/security/SessionManager.cpp src/security/SessionManager.h
    src/security/TaskCapability.cpp src/security/TaskCapability.h
    src/security/CardMatcher.cpp src/security/CardMatcher.h src/security/CardIndex.h
    src/security/SqlCipherStore.cpp src/security/SqlCipherStore.h
    src/security/UserDatabase.cpp src/security/UserDatabase.h
    src/security/DeviceBinding.cpp src/security/DeviceBinding.h
    src/security/AuditLog.cpp src/security/AuditLog.h
    src/security/PermissionMatrix.cpp src/security/PermissionMatrix.h
    src/security/Backup.cpp src/security/Backup.h
    src/security/BackupJob.cpp src/security/BackupJob.h
    src/security/RecoveryCode.cpp src/security/RecoveryCode.h)

# 只有 HostIdentity（ECDSA P-256）需要 mbedtls。缺失时跳过该文件，
# 其余安全组件照常构建。CI 上缺 mbedtls 会让身份用例静默消失，需在下游显式断言。
set(MBEDTLS_ROOT "${TERMINAL_VENDOR_DEPS}" CACHE PATH "mbedtls install prefix (contains include/ and lib/)")
find_path(MBEDTLS_INCLUDE_DIR mbedtls/ecdsa.h HINTS "${MBEDTLS_ROOT}/include")
find_library(MBEDTLS_CRYPTO_LIBRARY NAMES mbedcrypto HINTS "${MBEDTLS_ROOT}/lib" "${MBEDTLS_ROOT}/lib/x86_64-linux-gnu")
# 设备配对要写 CSR（mbedtls_x509write_csr_*），这些符号在 libmbedx509，不在 libmbedcrypto。
find_library(MBEDTLS_X509_LIBRARY NAMES mbedx509 HINTS "${MBEDTLS_ROOT}/lib" "${MBEDTLS_ROOT}/lib/x86_64-linux-gnu")
if(MBEDTLS_INCLUDE_DIR AND MBEDTLS_CRYPTO_LIBRARY)
    message(STATUS "pbr: mbedtls found at ${MBEDTLS_INCLUDE_DIR} -> HostIdentity enabled (T-03b)")
    list(APPEND TERMINAL_SECURITY_SOURCES src/security/HostIdentity.cpp src/security/HostIdentity.h)
    set(TERMINAL_SECURITY_HAVE_MBEDTLS ON)
else()
    message(STATUS "pbr: mbedtls not found -> HostIdentity (T-03b) skipped; pass -DMBEDTLS_ROOT=... to enable")
    set(TERMINAL_SECURITY_HAVE_MBEDTLS OFF)
endif()

# SQLCipher 路线由 F 裁决（§0.1）：直接调 C API，不走 Qt SQL 插件。
# 找不到库时必须 FATAL_ERROR —— 不得静默降级成普通 SQLite。
find_library(SQLCIPHER_LIB NAMES sqlcipher
    HINTS ${SQLCIPHER_ROOT}/lib ${SQLCIPHER_ROOT}/lib/x86_64-linux-gnu)
find_path(SQLCIPHER_INCLUDE_DIR sqlite3.h
    HINTS ${SQLCIPHER_ROOT}/include ${SQLCIPHER_ROOT}/include/sqlcipher
    PATH_SUFFIXES sqlcipher)
if(NOT SQLCIPHER_LIB OR NOT SQLCIPHER_INCLUDE_DIR)
    message(FATAL_ERROR
        "SQLCipher not found. Install libsqlcipher-dev or set SQLCIPHER_ROOT. "
        "Refusing to fall back to plain SQLite (T-10 requires encryption).")
endif()
message(STATUS "SQLCipher: ${SQLCIPHER_LIB} (headers ${SQLCIPHER_INCLUDE_DIR})")

add_library(terminal_security STATIC ${TERMINAL_SECURITY_SOURCES})
target_include_directories(terminal_security PUBLIC src)
target_link_libraries(terminal_security
    PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Concurrent OpenSSL::Crypto ${SQLCIPHER_LIB})
target_compile_definitions(terminal_security PRIVATE SQLITE_HAS_CODEC)
target_include_directories(terminal_security PRIVATE ${SQLCIPHER_INCLUDE_DIR})
target_compile_options(terminal_security PRIVATE -Wall -Wextra -Wpedantic)
if(TERMINAL_SECURITY_HAVE_MBEDTLS)
    target_include_directories(terminal_security PRIVATE ${MBEDTLS_INCLUDE_DIR})
    target_link_libraries(terminal_security PUBLIC ${MBEDTLS_CRYPTO_LIBRARY} ${MBEDTLS_X509_LIBRARY})
endif()

# BlueZ D-Bus 后端（蓝牙设置页 + 传输层 ensurePaired 共用）。
# 独立共享库：传输层（terminal_transports / terminal_core_base）与 QML 注册
# （terminal_ui）必须拿到同一个 BluetoothManager::instance()，静态库会被各自
# 链接成多份单例。只依赖 QtDBus，不引入 QML/Quick。
add_library(terminal_bluetooth SHARED
    src/bluetooth/BluetoothManager.cpp src/bluetooth/BluetoothManager.h
    src/bluetooth/BlueZAgent.cpp src/bluetooth/BlueZAgent.h
    src/bluetooth/BlueZModel.cpp src/bluetooth/BlueZModel.h
    src/bluetooth/BlueZSignalReceiver.cpp src/bluetooth/BlueZSignalReceiver.h
    src/bluetooth/BlueZWire.cpp src/bluetooth/BlueZWire.h)
target_include_directories(terminal_bluetooth PUBLIC src)
target_link_libraries(terminal_bluetooth PUBLIC Qt6::Core Qt6::DBus)
target_compile_options(terminal_bluetooth PRIVATE -Wall -Wextra -Wpedantic)

add_library(terminal_transports STATIC
    src/transport/TransportBase.h
    src/transport/PogoControlTransport.cpp src/transport/PogoControlTransport.h
    src/transport/BleTransport.cpp src/transport/BleTransport.h
    src/transport/HotspotLanTransport.cpp src/transport/HotspotLanTransport.h)
target_include_directories(terminal_transports PUBLIC src)
target_link_libraries(terminal_transports PUBLIC terminal_protocol terminal_i18n terminal_bluetooth Qt6::Core Qt6::Network Qt6::Bluetooth Qt6::SerialPort)
target_compile_options(terminal_transports PRIVATE -Wall -Wextra -Wpedantic)

# 联网门控：只依赖 Qt Core，单独成一个库，这样 terminal_music / terminal_system /
# terminal_ui 都能链它（它们不链 terminal_core，反向链接会成环）。
add_library(terminal_gate STATIC
    src/core/NetworkGate.cpp src/core/NetworkGate.h)
target_include_directories(terminal_gate PUBLIC src)
target_link_libraries(terminal_gate PUBLIC Qt6::Core)
target_compile_options(terminal_gate PRIVATE -Wall -Wextra -Wpedantic)
# 它会被链进共享库（terminal_music），必须 PIC，否则 aarch64 链接期报
# "dangerous relocation: unsupported relocation"。
set_target_properties(terminal_gate PROPERTIES POSITION_INDEPENDENT_CODE ON)
set_target_properties(terminal_gate PROPERTIES POSITION_INDEPENDENT_CODE ON)

# HyperVisor：独立进程，依赖 Qt Core/Network + SQLCipher。§4.2 的 DB 只读直连
# 需要以 mode=ro 打开用户库；它仍不写用户库（query_only + 白名单 SELECT）。
# 方案 §3：data_schema 解析被宿主与 daemon 共用，单独成库避免重复编译。
add_library(terminal_schema STATIC
    src/core/DataSchema.cpp src/core/DataSchema.h)
target_include_directories(terminal_schema PUBLIC src)
target_link_libraries(terminal_schema PUBLIC Qt6::Core)
target_compile_options(terminal_schema PRIVATE -Wall -Wextra -Wpedantic)

# 文案翻译表：必须 SHARED。terminal_music / terminal_system / terminal_ui 是
# 共享库，如果做成 STATIC，每个 .so 会各自复制一份词表与语言开关，
# SystemTools 里 setEnglish() 只改到自己那份，音乐/系统/UI 模块不会跟着切语言。
qt_add_library(terminal_i18n SHARED
    src/i18n/Translations.cpp src/i18n/Translations.h)
target_include_directories(terminal_i18n PUBLIC src)
target_link_libraries(terminal_i18n PUBLIC Qt6::Core)
target_compile_options(terminal_i18n PRIVATE -Wall -Wextra -Wpedantic)

add_library(terminal_hypervisor STATIC
    src/hypervisor/AdviceAsyncWorker.cpp src/hypervisor/AdviceAsyncWorker.h
    src/hypervisor/AdviceTextWriter.cpp src/hypervisor/AdviceTextWriter.h
    src/hypervisor/SharedStudentModel.cpp src/hypervisor/SharedStudentModel.h
    src/hypervisor/SharedStudentAdvisor.cpp src/hypervisor/SharedStudentAdvisor.h
    src/hypervisor/FeatureStore.cpp src/hypervisor/FeatureStore.h
    src/hypervisor/HypervisorAnalyticsStore.cpp src/hypervisor/HypervisorAnalyticsStore.h
    src/hypervisor/HypervisorEngine.cpp src/hypervisor/HypervisorEngine.h
    src/hypervisor/HypervisorIdentity.cpp src/hypervisor/HypervisorIdentity.h
    src/hypervisor/HypervisorIpc.cpp src/hypervisor/HypervisorIpc.h
    src/hypervisor/HypervisorPaths.cpp src/hypervisor/HypervisorPaths.h
    src/hypervisor/HypervisorReadStore.cpp src/hypervisor/HypervisorReadStore.h
    src/hypervisor/HypervisorOutboxSender.cpp src/hypervisor/HypervisorOutboxSender.h
    src/hypervisor/HypervisorTextFilter.cpp src/hypervisor/HypervisorTextFilter.h
    src/hypervisor/MqttClient.cpp src/hypervisor/MqttClient.h
    src/hypervisor/DeviceAdvertiser.cpp src/hypervisor/DeviceAdvertiser.h
    src/hypervisor/HypervisorServer.cpp src/hypervisor/HypervisorServer.h
    src/hypervisor/HypervisorTypes.h
    src/hypervisor/RuleEngine.cpp src/hypervisor/RuleEngine.h
    src/hypervisor/TlsRevocation.cpp src/hypervisor/TlsRevocation.h
    src/hypervisor/TrendModelClient.cpp src/hypervisor/TrendModelClient.h
    src/hypervisor/ServerSideAggregator.cpp src/hypervisor/ServerSideAggregator.h)
target_include_directories(terminal_hypervisor PUBLIC src)
target_link_libraries(terminal_hypervisor PUBLIC Qt6::Core Qt6::Network OpenSSL::Crypto ${SQLCIPHER_LIB} terminal_schema terminal_i18n)
target_include_directories(terminal_hypervisor PRIVATE ${SQLCIPHER_INCLUDE_DIR})
target_compile_definitions(terminal_hypervisor PRIVATE
    SQLITE_HAS_CODEC
    HYPERVISOR_DEFAULT_RULES="${CMAKE_CURRENT_SOURCE_DIR}/config/hypervisor-rules.default.json")
target_compile_options(terminal_hypervisor PRIVATE -Wall -Wextra -Wpedantic)

# 方案 §11.1：无头核心（不创建 QML 引擎），用于 10 用户轮换验收。
# 模块插件工程（manifest + 插件 .so + qml/），与 module-devkit 的模块工程同构。
if(TERMINAL_BUILD_GUI)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../modules/xiaotian" "${CMAKE_CURRENT_BINARY_DIR}/modules/xiaotian")
endif()  # TERMINAL_BUILD_GUI（modules/xiaotian）

qt_add_executable(orange_pi_terminal_headless src/app/HeadlessMain.cpp)
target_compile_definitions(orange_pi_terminal_headless PRIVATE ORANGE_PI_VERSION="${PROJECT_VERSION}")
# 方案 §5.10：--user-rotate 是测试构建专用参数，生产构建里必须被拒绝。
if(BUILD_TESTING)
    target_compile_definitions(orange_pi_terminal_headless PRIVATE TERMINAL_ALLOW_USER_ROTATE=1)
else()
    target_compile_definitions(orange_pi_terminal_headless PRIVATE TERMINAL_ALLOW_USER_ROTATE=0)
endif()

qt_add_executable(hypervisord src/hypervisor/main.cpp)
target_link_libraries(hypervisord PRIVATE terminal_hypervisor)
# 系统级部署在 /usr/libexec/orange-pi-terminal；SQLCipher 由安装树提供。
# rpath 必须相对 $ORIGIN：CMAKE_INSTALL_FULL_LIBDIR 在 Debian 是 /usr/lib/<triplet>、
# 在 Arch/Fedora 是 /usr/lib，写绝对值会让 daemon 在非 Debian 发行版上找不到库
# （实测 Arch 上启动即报 libsqlcipher.so.0 not found）。
file(RELATIVE_PATH HYPERVISOR_LIBRARY_FROM_BIN
     "${CMAKE_INSTALL_FULL_LIBEXECDIR}/orange-pi-terminal"
     "${CMAKE_INSTALL_FULL_LIBDIR}/orange-pi-terminal")
set_target_properties(hypervisord PROPERTIES
    OUTPUT_NAME mt-hypervisor
    BUILD_RPATH_USE_ORIGIN TRUE
    INSTALL_RPATH "$ORIGIN/${HYPERVISOR_LIBRARY_FROM_BIN}")

# 「关于本机」的 build 日期：每次构建由 CMake 重新生成 build-info.h。
# 不用 __DATE__：只改 QML 的增量构建不会重编 main.cpp，日期会停在旧值。
set(ORANGE_PI_BUILD_INFO "${CMAKE_CURRENT_BINARY_DIR}/build-info.h")
if(NOT EXISTS "${ORANGE_PI_BUILD_INFO}")
    file(WRITE "${ORANGE_PI_BUILD_INFO}"
        "// placeholder：首次构建时由 WriteBuildInfo.cmake 覆盖\n#pragma once\n#define ORANGE_PI_BUILD_DATE \"unknown\"\n")
endif()
add_custom_target(build_info ALL
    COMMAND ${CMAKE_COMMAND} "-DOUT=${ORANGE_PI_BUILD_INFO}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/WriteBuildInfo.cmake"
    BYPRODUCTS "${ORANGE_PI_BUILD_INFO}"
    COMMENT "Stamping build date"
    VERBATIM)

# 方案 §0.2-7：headless 不链接 QtQuick/Qml。core 拆成 base（Core/Network）
# 与 UI（ModulePageHost/AppNetworkApi）；headless 只链 base。
add_library(terminal_core_base STATIC
    src/core/MachineInfo.cpp src/core/MachineInfo.h
    src/core/DeveloperProbe.cpp src/core/DeveloperProbe.h
    src/core/TestRunner.cpp src/core/TestRunner.h
    src/core/ModuleManager.cpp src/core/ModuleManager.h
    src/core/ConnectionManager.cpp src/core/ConnectionManager.h
    src/core/RfidKey.cpp src/core/RfidKey.h
    src/core/HostEventDetector.h
    src/core/BridgeConnectionMonitor.h
    src/core/ModuleCardModel.cpp src/core/ModuleCardModel.h
    src/core/PageProvider.cpp src/core/PageProvider.h
    src/core/SessionStateMachine.cpp src/core/SessionStateMachine.h
    src/core/PackageReceiver.cpp src/core/PackageReceiver.h
    src/core/SecurityStatus.cpp src/core/SecurityStatus.h
    src/core/HypervisorClient.cpp src/core/HypervisorClient.h
    src/core/WorkerIpc.cpp src/core/WorkerIpc.h
    src/core/ModuleWorkerClient.cpp src/core/ModuleWorkerClient.h
    src/core/AppNetworkBroker.cpp src/core/AppNetworkBroker.h
    src/core/FileApiBroker.cpp src/core/FileApiBroker.h
    src/core/FileApi.cpp src/core/FileApi.h
    src/files/FileProtocol.h
    src/core/LaneGate.cpp src/core/LaneGate.h
    src/core/PowerStatus.cpp src/core/PowerStatus.h
    src/core/SecurityService.cpp src/core/SecurityService.h
    src/core/ModuleAdviceApi.cpp src/core/ModuleAdviceApi.h
    src/core/PrivacySettings.cpp src/core/PrivacySettings.h
    src/core/L1OutClient.cpp src/core/L1OutClient.h
    src/core/DemoMode.cpp src/core/DemoMode.h
    src/core/EdgeDiscovery.cpp src/core/EdgeDiscovery.h
    src/core/EdgePairing.cpp src/core/EdgePairing.h
    src/core/RtcClock.cpp src/core/RtcClock.h
    src/core/ModuleDataApi.cpp src/core/ModuleDataApi.h
    src/core/ModuleSummaryModel.cpp src/core/ModuleSummaryModel.h
    src/core/FetchBudget.cpp src/core/FetchBudget.h
    src/net/ModuleDiscovery.cpp src/net/ModuleDiscovery.h
    src/net/NetPolicy.cpp src/net/NetPolicy.h src/net/NetChannels.h
    src/net/PublicNetwork.cpp src/net/PublicNetwork.h
    src/net/NetworkPolicy.cpp src/net/NetworkPolicy.h
    src/net/NetworkPolicyController.cpp src/net/NetworkPolicyController.h
    src/app/OnboardingController.cpp src/app/OnboardingController.h)
target_include_directories(terminal_core_base PUBLIC src src/modules/api)
# build-info.h 由 build_info 目标生成（build 日期），只给需要它的源码用。
target_include_directories(terminal_core_base PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(terminal_core_base build_info)
target_link_libraries(terminal_core_base PUBLIC terminal_gate terminal_transports terminal_security terminal_routing terminal_hypervisor terminal_schema terminal_bluetooth Qt6::Core Qt6::Network Qt6::StateMachine)
target_compile_definitions(terminal_core_base PRIVATE PI_PACKAGE_TOOL="${CMAKE_INSTALL_PREFIX}/libexec/orange-pi-terminal/package_tool.py")
target_compile_definitions(terminal_core_base PRIVATE PI_MODULE_INSTALL_HELPER="${CMAKE_INSTALL_PREFIX}/libexec/orange-pi-terminal/module_install_helper.py")
# helper / package_tool 的绝对路径在**配置期**就烘焙进二进制，polkit 策略同理。
# 安装前缀统一为 /opt/orange-pi-terminal（deb 是正式产物，deploy_pi.sh 同口径）。
# deploy_pi.sh 不再用 --prefix 重定位到别的路径，避免 helper 路径对不上。
if(NOT CMAKE_INSTALL_PREFIX STREQUAL "/opt/orange-pi-terminal")
    message(WARNING "CMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX}：net-policy-helper 与 "
                    "package_tool 的路径会按此前缀烘焙；正式构建/部署请配置 "
                    "-DCMAKE_INSTALL_PREFIX=/opt/orange-pi-terminal，否则 helper 路径对不上。")
endif()
# 开发者选项 → 测试模式：把构建目录与源码根烘焙进二进制。
# 部署后应用在 /usr/bin 下找不到 CTestTestfile.cmake，测试列表会空/只剩脚本；
# 烘焙后开发机上从部署版也能直接发现整套 ctest（目录不存在时照常降级）。
target_compile_definitions(terminal_core_base PRIVATE
    ORANGE_PI_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    ORANGE_PI_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
if(ORANGE_PI_TEST_PREINSTALLED)
    target_compile_definitions(terminal_core_base PRIVATE ORANGE_PI_TEST_PREINSTALLED=1)
endif()
target_compile_options(terminal_core_base PRIVATE -Wall -Wextra -Wpedantic)
# 界面接点需要在没有 mbedtls 的构建里也能编译：身份那一块按此宏降级为
# "unavailable"，而不是让整个 core 依赖 mbedtls。
if(TERMINAL_SECURITY_HAVE_MBEDTLS)
    target_compile_definitions(terminal_core_base PRIVATE TERMINAL_HAVE_MBEDTLS=1)
endif()

if(TERMINAL_BUILD_GUI)
add_library(terminal_core STATIC
    src/core/ModulePageHost.cpp src/core/ModulePageHost.h
    src/core/AppNetworkApi.cpp src/core/AppNetworkApi.h)
target_link_libraries(terminal_core PUBLIC terminal_core_base Qt6::Qml Qt6::Quick)
target_compile_options(terminal_core PRIVATE -Wall -Wextra -Wpedantic)

# 方案 §0.2-7：无头核心只链 base（不引入 QtQuick/Qml）。
endif()  # TERMINAL_BUILD_GUI（terminal_core）
target_link_libraries(orange_pi_terminal_headless PRIVATE terminal_core_base)
# 界面接点需要在没有 mbedtls 的构建里也能编译：身份那一块按此宏降级为
# "unavailable"，而不是让整个 terminal_core 依赖 mbedtls。
if(TERMINAL_BUILD_GUI AND TERMINAL_SECURITY_HAVE_MBEDTLS)
    target_compile_definitions(terminal_core PRIVATE TERMINAL_HAVE_MBEDTLS=1)
endif()
# 安全状态页的独立预览程序（开发工具，不随产品安装）。
# 只加载 qml/SecurityStatusPage.qml，不碰 Main.qml，因此与 Z 的 T-09 零重叠；
# 也不链接 terminal_ui，所以不依赖 VLC SDK。
# 本地出站代理（独立进程）：四条网络栈按通道端口接进来，见 docs/networking.md。
add_executable(network_proxy src/net/proxy_main.cpp src/net/ProxyServer.cpp src/net/ProxyServer.h
    src/net/PublicNetwork.cpp src/net/PublicNetwork.h
    src/net/NetworkPolicy.cpp src/net/NetworkPolicy.h)
target_include_directories(network_proxy PRIVATE src)
if(TERMINAL_BUILD_CLI)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../mtcli ${CMAKE_CURRENT_BINARY_DIR}/mtcli)
endif()
# 测试模块的 manifest/.so 不依赖 QML，CLI 构建也要生成，demo 才能覆盖 129/130/131。
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../modules/test_devices" "${CMAKE_CURRENT_BINARY_DIR}/modules/test_devices")
target_link_libraries(network_proxy PRIVATE Qt6::Core Qt6::Network terminal_i18n)
target_compile_options(network_proxy PRIVATE -Wall -Wextra -Wpedantic)

# 每用户文件 daemon：唯一能访问家目录的组件；模块只能经宿主 API 使用。
add_executable(orange-pi-file-daemon src/files/file_daemon_main.cpp
    src/files/FileDaemonServer.cpp src/files/FileDaemonServer.h
    src/files/FileProtocol.h)
target_include_directories(orange-pi-file-daemon PRIVATE src)
target_link_libraries(orange-pi-file-daemon PRIVATE Qt6::Core Qt6::Network)
target_compile_options(orange-pi-file-daemon PRIVATE -Wall -Wextra -Wpedantic)

# root 策略写入器：由 Polkit/pkexec 调用，只接受 stdin 上的策略 JSON。
set(NET_POLICY_HELPER_INSTALL_PATH
    "${CMAKE_INSTALL_FULL_LIBEXECDIR}/orange-pi-terminal/net-policy-helper")
configure_file(packaging/com.orangepi.terminal.network-policy.policy.in
    "${CMAKE_CURRENT_BINARY_DIR}/com.orangepi.terminal.network-policy.policy" @ONLY)
target_compile_definitions(terminal_core_base PRIVATE
    PI_NET_POLICY_HELPER="${NET_POLICY_HELPER_INSTALL_PATH}")
add_executable(net_policy_helper src/net/net_policy_helper.cpp src/net/NetworkPolicy.cpp
    src/net/NetworkPolicy.h)
target_include_directories(net_policy_helper PRIVATE src)
target_link_libraries(net_policy_helper PRIVATE Qt6::Core terminal_i18n)
set_target_properties(net_policy_helper PROPERTIES OUTPUT_NAME net-policy-helper)
target_compile_options(net_policy_helper PRIVATE -Wall -Wextra -Wpedantic)
# 仅测试构建暴露 helper 的 --policy（审计缺陷 5）：契约测试与 NetworkPolicyController
# 的开发/测试模式要写临时路径。生产打包请显式 -DBUILD_TESTING=OFF，让 root helper
# 只认固定的 /etc/orange-pi-terminal/network-policy.json。
if(BUILD_TESTING)
    target_compile_definitions(net_policy_helper PRIVATE PI_NET_POLICY_HELPER_ALLOW_POLICY_PATH)
endif()

    if(TERMINAL_BUILD_GUI)
add_executable(security_preview tools/security_preview/main.cpp)
target_link_libraries(security_preview PRIVATE terminal_core Qt6::Quick)
target_compile_definitions(security_preview PRIVATE
    PREVIEW_PAGE="${CMAKE_CURRENT_SOURCE_DIR}/qml/SecurityStatusPage.qml")

    endif()  # TERMINAL_BUILD_GUI（security_preview）
if(TERMINAL_BUILD_GUI)
add_library(terminal_music SHARED
    src/ui/MusicService.cpp src/ui/MusicService.h)
target_include_directories(terminal_music PUBLIC src)
target_link_libraries(terminal_music PUBLIC terminal_gate Qt6::Core Qt6::Network terminal_i18n)
target_compile_definitions(terminal_music PRIVATE TERMINAL_MUSIC_API_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/music_api")

add_library(terminal_system SHARED
    src/ui/SystemTools.cpp src/ui/SystemTools.h src/ui/PerformanceMonitor.cpp src/ui/PerformanceMonitor.h
    src/ui/SystemVolume.cpp src/ui/SystemVolume.h
    src/ui/RemovableStorage.cpp src/ui/RemovableStorage.h
    src/ui/DesktopShell.cpp src/ui/DesktopShell.h
    src/ui/ViperBrowserController.cpp src/ui/ViperBrowserController.h
    src/ui/TimeSyncClient.cpp src/ui/TimeSyncClient.h)
target_include_directories(terminal_system PUBLIC src)
target_include_directories(terminal_system PRIVATE
    ../third_party/Viper-Browser/src/core
    ../third_party/Viper-Browser/src
    ../third_party/Viper-Browser/src/core
    ../third_party/Viper-Browser/src/core/adblock
    ../third_party/Viper-Browser/src/core/app
    ../third_party/Viper-Browser/src/core/autofill
    ../third_party/Viper-Browser/src/core/bookmarks
    ../third_party/Viper-Browser/src/core/cache
    ../third_party/Viper-Browser/src/core/cookies
    ../third_party/Viper-Browser/src/core/credentials
    ../third_party/Viper-Browser/src/core/database
    ../third_party/Viper-Browser/src/core/database/sqlite
    ../third_party/Viper-Browser/src/core/downloads
    ../third_party/Viper-Browser/src/core/extensions
    ../third_party/Viper-Browser/src/core/highlighters
    ../third_party/Viper-Browser/src/core/history
    ../third_party/Viper-Browser/src/core/icons
    ../third_party/Viper-Browser/src/core/ipc
    ../third_party/Viper-Browser/src/core/network
    ../third_party/Viper-Browser/src/core/search
    ../third_party/Viper-Browser/src/core/session
    ../third_party/Viper-Browser/src/core/settings
    ../third_party/Viper-Browser/src/core/text_finder
    ../third_party/Viper-Browser/src/core/threading
    ../third_party/Viper-Browser/src/core/url_suggestion
    ../third_party/Viper-Browser/src/core/user_agents
    ../third_party/Viper-Browser/src/core/user_scripts
    ../third_party/Viper-Browser/src/core/utility
    ../third_party/Viper-Browser/src/core/web
    ../third_party/Viper-Browser/src/ui
    ../third_party/Viper-Browser/src/ui/adblock
    ../third_party/Viper-Browser/src/ui/autofill
    ../third_party/Viper-Browser/src/ui/bookmarks
    ../third_party/Viper-Browser/src/ui/cookies
    ../third_party/Viper-Browser/src/ui/downloads)
target_link_libraries(terminal_system PUBLIC terminal_music Qt6::Gui Qt6::Bluetooth Qt6::TextToSpeech Qt6::WebEngineQuick
    PRIVATE terminal_i18n
    PRIVATE Qt6::Widgets Qt6::WebEngineWidgets Qt6::Multimedia viper-core viper-ui)
# Viper-Browser 静态链接了一份完整 SQLite（libviper-sqlite3.a），它的 sqlite3_* 是
# 强符号；主程序另外链接了 libsqlcipher.so（也有同名强符号）。两者同时出现在动态
# 符号表里时，动态链接器只会绑定其中一个：sqlite3_open 走 A 副本、sqlcipher_activate
# 走 B 副本，两套全局状态互不知晓，表现为 sqlite3_initialize 自锁、登录后窗口无响应。
# 把这个静态库的符号本地化，Viper 内部仍用自己的副本，外部统一用 libsqlcipher。
target_link_options(terminal_system PRIVATE "LINKER:--exclude-libs,libviper-sqlite3.a")
# 语音引擎数据目录：构建树内直接可用；安装后优先读 share/orange-pi-terminal。
target_compile_definitions(terminal_system PRIVATE TERMINAL_TTS_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
endif()  # TERMINAL_BUILD_GUI（terminal_music/system）

if(TERMINAL_BUILD_GUI)
qt_add_library(terminal_ui SHARED
    src/ui/TerminalUi.cpp src/ui/TerminalUi.h
    src/ui/BlurItem.cpp src/ui/BlurItem.h src/ui/TextFormatter.h
    src/ui/PetSpriteItem.cpp src/ui/PetSpriteItem.h
    src/ui/PetLibrary.cpp src/ui/PetLibrary.h
    src/ui/GstVideoItem.cpp src/ui/GstVideoItem.h)
target_compile_definitions(terminal_ui PRIVATE ARKPETS_CONVERTER_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/tools/arkpets")
target_include_directories(terminal_ui PUBLIC src)
target_link_libraries(terminal_ui PUBLIC Qt6::Quick Qt6::Qml PRIVATE terminal_vlc terminal_bluetooth Qt6::QuickControls2 Qt6::OpenGL Qt6::Network terminal_i18n)
# UI 层与两个主可执行此前没有开警告：13 个库/工具 target 都有 -Wall -Wextra -Wpedantic，
# 唯独最活跃的 src/ui 与 src/app 裸奔，回归不会被发现。实测加上后当前为 0 警告。
target_compile_options(terminal_ui PRIVATE -Wall -Wextra -Wpedantic)

# ── 中文语音引擎：vendored flite + 音节单元拼接 ──
# 默认直接构建 third_party/flite（免安装、无外部依赖）；
# 交叉编译或想复用系统 flite 时，用 -DFLITE_ROOT=<已构建的 flite 源码树> 覆盖。
set(FLITE_ROOT "" CACHE PATH "可选：已构建的 flite 源码树（含 include/ 与 build/<arch>/lib/libflite.a）")

# flite 的构建目录是 build/$(TARGET_PLATFORM)，而 TARGET_PLATFORM=$(TARGET_CPU)-$(TARGET_OS)
# （见 config/common_make_rules），例如 x86_64-pc-linux-gnu 会落成 x86_64-linux-gnu。
# 在 Debian/Ubuntu（含树莓派目标）上这恰好等于 CMAKE_LIBRARY_ARCHITECTURE（dpkg multiarch），
# 所以第一分支保持原行为不变。该变量在 Arch/Gentoo/Fedora 等发行版上不存在，直接拼会得到
# build//lib 这种空目录名，链接期报「找不到 libflite.a」，因此补两条兜底：
#   1) 交叉编译但工具链没让 CMake 探测到 multiarch 时，从编译器名推（aarch64-linux-gnu-gcc）；
#   2) 宿主编译非 Debian 时，问 flite 自带的 config.guess 去掉 vendor 段。
if(CMAKE_LIBRARY_ARCHITECTURE)
    set(ORPI_FLITE_PLATFORM "${CMAKE_LIBRARY_ARCHITECTURE}")
elseif(CMAKE_CROSSCOMPILING)
    get_filename_component(_flite_cc_name "${CMAKE_C_COMPILER}" NAME_WE)
    if(_flite_cc_name MATCHES "^[A-Za-z0-9_]+-")
        string(REGEX REPLACE "-gcc(.*)$|-clang(.*)$|-cc(.*)$" "" ORPI_FLITE_PLATFORM "${_flite_cc_name}")
    else()
        set(ORPI_FLITE_PLATFORM "${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
    endif()
    unset(_flite_cc_name)
else()
    set(_flite_guess "")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/flite/config.guess")
        execute_process(
            COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/flite/config.guess"
            OUTPUT_VARIABLE _flite_guess
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
    endif()
    # x86_64-pc-linux-gnu → x86_64-linux-gnu（去掉 vendor 段）
    if(_flite_guess MATCHES "^([^-]+)-[^-]+-(.+)$")
        set(ORPI_FLITE_PLATFORM "${CMAKE_MATCH_1}-${CMAKE_MATCH_2}")
    else()
        set(ORPI_FLITE_PLATFORM "${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
    endif()
    unset(_flite_guess)
endif()
message(STATUS "flite 构建目录平台：${ORPI_FLITE_PLATFORM}")

if(FLITE_ROOT)
    set(FLITE_INCLUDE_DIR "${FLITE_ROOT}/include")
    set(FLITE_LIBRARY "${FLITE_ROOT}/build/${ORPI_FLITE_PLATFORM}/lib/libflite.a")
    set(FLITE_LEX_LIBRARY "${FLITE_ROOT}/build/${ORPI_FLITE_PLATFORM}/lib/libflite_cmulex.a")
    set(FLITE_EN_LIBRARY "${FLITE_ROOT}/build/${ORPI_FLITE_PLATFORM}/lib/libflite_usenglish.a")
    if(NOT EXISTS "${FLITE_LIBRARY}")
        message(FATAL_ERROR "找不到 ${FLITE_LIBRARY}，请先在 flite 源码树里 make -C src")
    endif()
else()
    set(FLITE_BUILD_DIR "${CMAKE_BINARY_DIR}/third_party-flite")
    set(FLITE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/flite")
    set(FLITE_INCLUDE_DIR "${FLITE_BUILD_DIR}/include")
    set(FLITE_LIBRARY "${FLITE_BUILD_DIR}/build/${ORPI_FLITE_PLATFORM}/lib/libflite.a")
    set(FLITE_LEX_LIBRARY "${FLITE_BUILD_DIR}/build/${ORPI_FLITE_PLATFORM}/lib/libflite_cmulex.a")
    set(FLITE_EN_LIBRARY "${FLITE_BUILD_DIR}/build/${ORPI_FLITE_PLATFORM}/lib/libflite_usenglish.a")
    # 交叉编译时把目标 triplet 传给 flite 的 configure，避免它按宿主编译器猜 host。
    set(FLITE_HOST_ARG "")
    if(CMAKE_CROSSCOMPILING)
        get_filename_component(_flite_cc_name "${CMAKE_C_COMPILER}" NAME_WE)
        if(_flite_cc_name MATCHES "^[A-Za-z0-9_]+-")
            # gcc 风格：aarch64-linux-gnu-gcc → aarch64-linux-gnu
            string(REGEX REPLACE "-gcc(.*)$|-clang(.*)$|-cc(.*)$" "" _flite_triplet "${_flite_cc_name}")
        else()
            # clang / cc 这类没有 triplet 前缀的编译器：按目标架构拼 canonical triplet。
            # 直接拿编译器名当 --host 会让 config.sub 报 "machine `clang' not recognized"。
            set(_flite_triplet "${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        endif()
        set(FLITE_HOST_ARG "--host=${_flite_triplet}")
        # configure 只拿到 CC/CXX 名字，--target/--sysroot 必须写进 CC 本身：
        # 传 CFLAGS/LDFLAGS 会把工具链里的 -nodefaultlibs 带进 configure 的链接
        # 自检，直接报 "C compiler cannot create executables"。
        set(FLITE_CC "${CMAKE_C_COMPILER} --target=${_flite_triplet} --sysroot=${CMAKE_SYSROOT}")
        set(FLITE_CXX "${CMAKE_CXX_COMPILER} --target=${_flite_triplet} --sysroot=${CMAKE_SYSROOT}")
    else()
        set(FLITE_CC "${CMAKE_C_COMPILER}")
        set(FLITE_CXX "${CMAKE_CXX_COMPILER}")
    endif()
    add_custom_command(
        OUTPUT "${FLITE_LIBRARY}"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${FLITE_BUILD_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${FLITE_SOURCE_DIR}" "${FLITE_BUILD_DIR}"
        COMMAND ${CMAKE_COMMAND} -E chdir "${FLITE_BUILD_DIR}"
                ${CMAKE_COMMAND} -E env "CC=${FLITE_CC}" "CXX=${FLITE_CXX}"
                ./configure -q --with-audio=none ${FLITE_HOST_ARG}
        COMMAND ${CMAKE_COMMAND} -E chdir "${FLITE_BUILD_DIR}" make -C src -j
        COMMAND ${CMAKE_COMMAND} -E chdir "${FLITE_BUILD_DIR}" make -C lang/cmulex -j
        COMMAND ${CMAKE_COMMAND} -E chdir "${FLITE_BUILD_DIR}" make -C lang/usenglish -j
        BYPRODUCTS "${FLITE_LEX_LIBRARY}" "${FLITE_EN_LIBRARY}"
        DEPENDS "${FLITE_SOURCE_DIR}/configure"
        COMMENT "构建 vendored flite（只构建 libflite，跳过音色与文档）"
        VERBATIM)
    add_custom_target(flite_vendored DEPENDS "${FLITE_LIBRARY}")
endif()
endif()  # TERMINAL_BUILD_GUI（terminal_ui）
if(TERMINAL_BUILD_GUI)
add_executable(terminal_flite_zh tts/flite/zh_engine.c tts/flite/zh_main.c)
target_include_directories(terminal_flite_zh PRIVATE "${FLITE_INCLUDE_DIR}")
# 英文前端（cmulex + usenglish）只在有 slt flitevox 时用得到，但一起链进来最简单
target_link_libraries(terminal_flite_zh PRIVATE "${FLITE_EN_LIBRARY}" "${FLITE_LEX_LIBRARY}" "${FLITE_LIBRARY}" m pthread)
if(TARGET flite_vendored)
    add_dependencies(terminal_flite_zh flite_vendored)
endif()
install(TARGETS terminal_flite_zh RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT TerminalRuntime)
install(DIRECTORY ${ORPI_RESOURCES_DIR}/voices DESTINATION share/orange-pi-terminal COMPONENT TerminalRuntime)
install(FILES ${ORPI_RESOURCES_DIR}/tts/zh_dict.bin ${ORPI_RESOURCES_DIR}/tts/cmu_us_slt.flitevox DESTINATION share/orange-pi-terminal/tts COMPONENT TerminalRuntime)
install(FILES tts/flite/LICENSE-flite.txt DESTINATION share/orange-pi-terminal/licenses/flite COMPONENT TerminalRuntime)
install(FILES ../third_party/flite/COPYING ../third_party/flite/ACKNOWLEDGEMENTS
        DESTINATION share/orange-pi-terminal/licenses/flite/upstream COMPONENT TerminalRuntime)

# ── 自研 GStreamer 播放内核 ──
# 开发头文件随仓库提供（third_party/gst/<arch>，由 tools/fetch_gst_headers.sh 生成），
# 不需要在新机器上安装 *-dev 包；运行时用系统已有的 GStreamer（Qt Multimedia 本来就依赖它）。
if(CMAKE_CROSSCOMPILING)
    set(GST_ROOT "${CMAKE_SYSROOT}/usr")
    set(GST_GLIB_ARCH "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-gnu/glib-2.0/include")
else()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        set(GST_ARCH arm64)
    else()
        set(GST_ARCH amd64)
    endif()
    set(GST_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/gst/${GST_ARCH}")
    set(GST_GLIB_ARCH "${GST_ROOT}/include/glib-arch")
    if(NOT EXISTS "${GST_ROOT}/include/glib-arch/glibconfig.h")
        message(FATAL_ERROR
            "缺少 ${GST_ROOT}。请执行 `${CMAKE_CURRENT_SOURCE_DIR}/../tools/fetch_gst_headers.sh` 生成（免 root）。")
    endif()
    target_link_directories(terminal_ui PRIVATE "${GST_ROOT}/lib")
endif()
target_include_directories(terminal_ui PUBLIC
    "${GST_ROOT}/include/gstreamer-1.0"
    "${GST_ROOT}/include/glib-2.0"
    "${GST_GLIB_ARCH}")
target_link_libraries(terminal_ui PRIVATE gstreamer-1.0 gstapp-1.0 gstvideo-1.0 gobject-2.0 glib-2.0)

# 最小视频探针（开发/性能测试用，不参与安装）
# 模块 worker 入口（T-11）：独立进程加载模块 .so，由 systemd unit 约束沙箱。
endif()  # TERMINAL_BUILD_GUI（flite）
qt_add_executable(module_worker src/core/module_worker_main.cpp src/core/WorkerIpc.cpp)
target_include_directories(module_worker PRIVATE src)
target_link_libraries(module_worker PRIVATE Qt6::Core Qt6::Network)
target_compile_options(module_worker PRIVATE -Wall -Wextra -Wpedantic)

qt_add_executable(kdf_bench tools/kdf_bench.cpp)
target_link_libraries(kdf_bench PRIVATE terminal_security Qt6::Core)

if(TERMINAL_BUILD_GUI)
qt_add_executable(tv_probe tools/tv_probe.cpp)
target_link_libraries(tv_probe PRIVATE terminal_ui Qt6::Quick)


endif()  # TERMINAL_BUILD_GUI（tv_probe）
if(TERMINAL_BUILD_GUI)
qt_add_executable(orange_pi_terminal
    src/main.cpp src/app/TerminalApplication.cpp src/app/TerminalApplication.h
    src/app/TerminalOptions.cpp src/app/TerminalOptions.h
    src/app/TerminalRuntime.cpp src/app/TerminalRuntime.h
    src/app/DiagnosticRunner.cpp src/app/DiagnosticRunner.h
    src/app/AdminInitializer.cpp src/app/AdminInitializer.h)
target_include_directories(orange_pi_terminal PRIVATE ../third_party/Viper-Browser/src/core/network)
target_link_libraries(orange_pi_terminal PRIVATE terminal_security terminal_core)
# 登录页右上角显示版本号；与 CMake project(VERSION) 保持单一来源。
target_compile_definitions(orange_pi_terminal PRIVATE ORANGE_PI_VERSION="${PROJECT_VERSION}")
# 主可执行同样补警告选项（此前只有 13 个库/工具 target 有）。
target_compile_options(orange_pi_terminal PRIVATE -Wall -Wextra -Wpedantic)

set(TERMINAL_LIBRARY_DIR "${CMAKE_INSTALL_LIBDIR}/orange-pi-terminal")
foreach(module IN ITEMS terminal_music terminal_system terminal_ui terminal_i18n terminal_bluetooth)
    set_target_properties(${module} PROPERTIES
        VERSION ${PROJECT_VERSION} SOVERSION 1
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib/orange-pi-terminal"
        BUILD_RPATH_USE_ORIGIN TRUE INSTALL_RPATH "$ORIGIN")
endforeach()
file(RELATIVE_PATH TERMINAL_LIBRARY_FROM_BIN "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}/orange-pi-terminal")
set_target_properties(orange_pi_terminal PROPERTIES
    BUILD_RPATH_USE_ORIGIN TRUE INSTALL_RPATH "$ORIGIN/${TERMINAL_LIBRARY_FROM_BIN}")
# v16：无头产物也必须带 RUNPATH，否则安装后缺 Qt/sqlcipher 起不来（两台无头机）。
set_target_properties(orange_pi_terminal_headless PROPERTIES
    BUILD_RPATH_USE_ORIGIN TRUE INSTALL_RPATH "$ORIGIN/${TERMINAL_LIBRARY_FROM_BIN}")
# network_proxy 链接 terminal_i18n（共享库，装在 <libdir>/orange-pi-terminal），
# 但它是从 /usr/bin 启动的独立单元（DynamicUser），没有 rpath 就找不到
# libterminal_i18n.so.1 —— 表现为 systemd 报 status=127 且反复重启直到
# start-limit-hit，日志里只有 "error while loading shared libraries"。
set_target_properties(network_proxy PROPERTIES
    BUILD_RPATH_USE_ORIGIN TRUE INSTALL_RPATH "$ORIGIN/${TERMINAL_LIBRARY_FROM_BIN}")
set(UI_QML_FILES qml/Main.qml qml/Theme.qml qml/I18n.qml qml/GlassSurface.qml qml/CarText.qml qml/CarButton.qml qml/CarField.qml qml/MaterialIcon.qml qml/IconButton.qml qml/AppIcon.qml qml/AppLauncher.qml qml/ApplicationDrawer.qml qml/StatusDock.qml qml/SettingsGroup.qml qml/FloatingKeyboard.qml qml/MusicPlayer.qml qml/VideoPlayer.qml)
list(APPEND UI_QML_FILES qml/RightSlidePage.qml)
# 浏览器内嵌视频播放层：克隆自 VideoPlayer 的播放态，去掉文件库，
# 挂在 browserFlick 上做覆盖层（不切 section，WebEngineView 不被回收）。
list(APPEND UI_QML_FILES qml/BrowserVideoPlayer.qml)
# 模块页面随插件包一起安装（见 modules/<模块>/CMakeLists.txt 的 package 目录），
# 不再有独立的 pages/ 目录：页面由 ModuleManager 按 manifest 的 qml_page 加载，
# 与花盆等插件模块走同一条路径。
list(APPEND UI_QML_FILES qml/ReadOnlyTextView.qml)
list(APPEND UI_QML_FILES qml/AboutDevicePage.qml qml/CreditsPage.qml)
# 致谢页最下面的彩蛋：砖块就是致谢清单里的开源组件。
list(APPEND UI_QML_FILES qml/CreditsBreakout.qml)
list(APPEND UI_QML_FILES qml/NetworkPermissionsPage.qml)
# 设置 → 网络连接管理 → WiFi 配网（§5.7）。
list(APPEND UI_QML_FILES qml/HotspotSettings.qml qml/NumberPad.qml qml/KeyboardAvoid.qml qml/DemoModulePage.qml)
# 设置 →「蓝牙连接」：BlueZ 适配器开关、扫描、已知设备、配对助手与 profile 连接。
list(APPEND UI_QML_FILES qml/BluetoothSettingsPage.qml)
list(APPEND UI_QML_FILES qml/WifiSettings.qml)
# 设置页重做（2026-12-02）：分栏外壳 + 行/分组/提示/分段四个基础组件。
list(APPEND UI_QML_FILES qml/EdgeCloudSettings.qml)
list(APPEND UI_QML_FILES qml/PersonalizationSettingsPage.qml)
list(APPEND UI_QML_FILES qml/BrowserSettingsPage.qml)
list(APPEND UI_QML_FILES qml/PerformanceOverlay.qml)
list(APPEND UI_QML_FILES qml/SettingsPreviewChoice.qml qml/SettingsPage.qml qml/SettingsPane.qml qml/SettingsSection.qml qml/SettingsRow.qml qml/SettingsRowAction.qml qml/ChoiceRow.qml qml/SettingsPopupSelect.qml qml/SettingsHint.qml qml/SettingsSegmented.qml)
list(APPEND UI_QML_FILES qml/PageHeader.qml qml/PageScaffold.qml qml/SurfaceCard.qml qml/ListRow.qml qml/EmptyState.qml qml/M3Button.qml qml/SegmentedButtons.qml)
list(APPEND UI_QML_FILES qml/DeveloperSettingsPage.qml)
list(APPEND UI_QML_FILES qml/DisplaySettingsPage.qml qml/VoiceSettingsPage.qml)
list(APPEND UI_QML_FILES qml/SecuritySettingsPage.qml)
# v2.3：「数据」分类页与它的用户数据子组件（从 UserSecurityPage 裁剪而来）。
list(APPEND UI_QML_FILES qml/DataSettingsPage.qml
    qml/BatterySettingsPage.qml qml/DataUserSection.qml)
list(APPEND UI_QML_FILES qml/AdviceWidgetsPanel.qml qml/AdviceSettingsPage.qml)
list(APPEND UI_QML_FILES qml/TestModePanel.qml)
set_source_files_properties(qml/BrowserScroll.js PROPERTIES QT_RESOURCE_ALIAS BrowserScroll.js)
list(APPEND UI_QML_FILES qml/BrowserWheel.qml qml/DirectionWheel.qml)
set_source_files_properties(qml/ContextScroll.js PROPERTIES QT_RESOURCE_ALIAS ContextScroll.js)
set_source_files_properties(qml/WheelStrings.js PROPERTIES QT_RESOURCE_ALIAS WheelStrings.js)
list(APPEND UI_QML_FILES qml/MusicText.qml)
list(APPEND UI_QML_FILES qml/PictureViewer.qml qml/FileThumbnail.qml)
list(APPEND UI_QML_FILES qml/EditorToolbar.qml)
list(APPEND UI_QML_FILES qml/QuickPanelTile.qml)
list(APPEND UI_QML_FILES qml/KeyboardKey.qml)
list(APPEND UI_QML_FILES qml/PinPad.qml qml/Avatar.qml qml/UserPicker.qml qml/LoginPage.qml qml/LockScreen.qml qml/SessionGate.qml)
# 删账户等待层（删完到下一个界面之间的至少 4 秒）。
list(APPEND UI_QML_FILES qml/AdminDeleteWait.qml)
# 数据页的目标 U 盘选择器（用户只看得到盘名，不展示地址与后缀）。
list(APPEND UI_QML_FILES qml/UsbDevicePicker.qml)
list(APPEND UI_QML_FILES qml/HypervisorAdviceView.qml)
# 恢复码导出到 U 盘（开机向导 / 其他用户 / 锁屏三处复用）。
list(APPEND UI_QML_FILES qml/RecoveryExport.qml)
# 锁屏上的创建新用户（验 PIN -> 填表 -> 恢复码）。
list(APPEND UI_QML_FILES qml/LockCreateUser.qml)
# 「我已抄写」的 5 秒确认（三处恢复码共用）。
list(APPEND UI_QML_FILES qml/RecoveryAckConfirm.qml)
# 首次开机向导（OOBE）：七个子目录文件按 basename 平铺到模块根，
# 这样 OnboardingWizard.qml 里的 Loader 可以直接用 "WelcomeStep.qml" 之类的相对路径。
list(APPEND UI_QML_FILES
    qml/onboarding/OnboardingWizard.qml
    qml/onboarding/ProgressHeader.qml
    qml/onboarding/WelcomeStep.qml
    qml/onboarding/AdminStep.qml
    qml/onboarding/RecoveryStep.qml
    qml/onboarding/NetworkStep.qml
    qml/onboarding/DoneStep.qml)
list(APPEND UI_QML_FILES qml/TaskFinishDialog.qml)
# 设置 →「设备与模块」：模块授权 / 桥板与卡片 / 设备绑定 / 诊断四段。
# 连接管理页的齿轮与设备图标已下线，内容全部收进这一页。
list(APPEND UI_QML_FILES qml/DeviceModuleSettingsPage.qml)
# 设备绑定：冲突/访客/审批三处弹窗（_feat-device-binding/设计.md §4.3/§4.4/§6）。
list(APPEND UI_QML_FILES qml/DeviceBindingDialogs.qml)
# 注意：啸天围界与血压读数的页面属于**模块包**（modules/*/qml），
# 不注册进宿主资源，由 ModulePageHost 在独立引擎里从模块包加载。
list(APPEND UI_QML_FILES qml/BlurCache.qml)
list(APPEND UI_QML_FILES qml/CachedBlur.qml)
list(APPEND UI_QML_FILES qml/StartupSplash.qml)
list(APPEND UI_QML_FILES qml/TimeTools.qml)
list(APPEND UI_QML_FILES qml/AlarmEngine.qml)
list(APPEND UI_QML_FILES qml/TimePane.qml)
list(APPEND UI_QML_FILES qml/TimeSync.qml)
list(APPEND UI_QML_FILES qml/TimeSyncSettings.qml)
list(APPEND UI_QML_FILES qml/WeatherTools.qml)
list(APPEND UI_QML_FILES qml/WeatherEngine.qml)
list(APPEND UI_QML_FILES qml/WeatherSettings.qml)
list(APPEND UI_QML_FILES qml/UserSecurityPage.qml qml/NetworkPermissionsSettingsPage.qml)
# 用户与权限主页：五张分类卡片（子目录文件按 basename 平铺到模块根）。
list(APPEND UI_QML_FILES qml/Speech.qml)
set_source_files_properties(qml/TimeMath.js PROPERTIES QT_RESOURCE_ALIAS TimeMath.js)
set_source_files_properties(qml/WeatherMath.js PROPERTIES QT_RESOURCE_ALIAS WeatherMath.js)
list(APPEND UI_QML_FILES qml/DesktopPet.qml)
list(APPEND UI_QML_FILES qml/PetManager.qml)
list(APPEND UI_QML_FILES qml/TvPlayer.qml)
list(APPEND UI_QML_FILES qml/SecurityStatusPage.qml)
# 分屏准备（2026-12）：模块页从 Main.qml 抽成独立文件，Main 通过 host 注入
# activeActions / activeSession。默认的 RESOURCE_ALIAS（下面的 foreach）会把
# 文件平铺到 QML 模块根，所以 Main 里 Loader 的 source 用 "ModulePage.qml"。
list(APPEND UI_QML_FILES qml/views/ModulePage.qml)
foreach(qml_file IN LISTS UI_QML_FILES)
    get_filename_component(qml_name "${qml_file}" NAME)
    set_source_files_properties("${qml_file}" PROPERTIES QT_RESOURCE_ALIAS "${qml_name}")
endforeach()
set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set_source_files_properties(qml/I18n.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set_source_files_properties(qml/Speech.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
endif()  # TERMINAL_BUILD_GUI（主程序）
if(TERMINAL_BUILD_GUI)
qt_add_qml_module(terminal_ui URI OrangePiTerminal NO_PLUGIN
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/OrangePiTerminal"
    RESOURCE_PREFIX /qt/qml VERSION 1.0 QML_FILES ${UI_QML_FILES}
        qml/BrowserScroll.js qml/ContextScroll.js qml/WheelStrings.js qml/TimeMath.js qml/WeatherMath.js)
file(GLOB MATERIAL_ICONS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/qml/icons/material/dark/*.svg" "${CMAKE_CURRENT_SOURCE_DIR}/qml/icons/material/light/*.svg")
# 设置页专用图标（Lucide 线性风格），独立目录 + s_ 前缀，不影响全局 Material 资源。
file(GLOB SETTINGS_ICONS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/qml/icons/settings/dark/*.svg" "${CMAKE_CURRENT_SOURCE_DIR}/qml/icons/settings/light/*.svg")
set_source_files_properties(${ORPI_RESOURCES_DIR}/fonts/GoogleSans.ttf PROPERTIES QT_RESOURCE_ALIAS GoogleSans.ttf)
set_source_files_properties(${ORPI_RESOURCES_DIR}/fonts/OFL.txt PROPERTIES QT_RESOURCE_ALIAS OFL.txt)
set_source_files_properties(${ORPI_RESOURCES_DIR}/fonts/TRADEMARKS.md PROPERTIES QT_RESOURCE_ALIAS TRADEMARKS.md)
qt_add_resources(terminal_ui icons PREFIX /icons BASE qml/icons FILES qml/icons/extension.svg qml/icons/eraser.svg qml/icons/module-default.svg qml/icons/browser-new-tab.svg ${MATERIAL_ICONS})
qt_add_resources(terminal_ui settings_icons PREFIX /icons BASE qml/icons FILES ${SETTINGS_ICONS})
qt_add_resources(terminal_ui google_sans PREFIX /fonts FILES ${ORPI_RESOURCES_DIR}/fonts/GoogleSans.ttf ${ORPI_RESOURCES_DIR}/fonts/OFL.txt ${ORPI_RESOURCES_DIR}/fonts/TRADEMARKS.md)
qt_add_resources(terminal_system pinyin_dictionary PREFIX /pinyin BASE ${ORPI_RESOURCES_DIR}/pinyin FILES ${ORPI_RESOURCES_DIR}/pinyin/pinyin_simp.dict.yaml ${ORPI_RESOURCES_DIR}/pinyin/phrases.tsv ${ORPI_RESOURCES_DIR}/pinyin/LICENSE ${ORPI_RESOURCES_DIR}/pinyin/AUTHORS ${ORPI_RESOURCES_DIR}/pinyin/PYPINYIN-LICENSE ${ORPI_RESOURCES_DIR}/pinyin/SOURCES.md)
qt_add_resources(terminal_system pinyin_frequency PREFIX /pinyin BASE ${ORPI_RESOURCES_DIR}/pinyin FILES ${ORPI_RESOURCES_DIR}/pinyin/jieba-dict.txt ${ORPI_RESOURCES_DIR}/pinyin/JIEBA-LICENSE)
# 应用图标（2026-11-22 换成正式 logo）：SVG 给窗口/托盘用，256 PNG 给启动期
# QSplashScreen 用（QML 引擎起来之前只有它可用，SVG 还要依赖 svg 插件，PNG 更稳）。
set_source_files_properties(${ORPI_RESOURCES_DIR}/icons/pi-terminal-icon.svg PROPERTIES QT_RESOURCE_ALIAS pi-terminal-icon.svg)
# 窗口/任务栏图标用多尺寸 PNG：和启动画面同一张图，也不依赖 svg 图标插件。
set(_orpi_app_icon_pngs "")
foreach(_orpi_icon_size 16 24 32 48 64 96 128 256 512)
    set(_orpi_icon_png ${ORPI_RESOURCES_DIR}/icons/png/pi-terminal-icon-${_orpi_icon_size}.png)
    set_source_files_properties(${_orpi_icon_png} PROPERTIES
        QT_RESOURCE_ALIAS pi-terminal-icon-${_orpi_icon_size}.png)
    list(APPEND _orpi_app_icon_pngs ${_orpi_icon_png})
endforeach()
qt_add_resources(terminal_ui app_icon PREFIX /icons
    FILES ${ORPI_RESOURCES_DIR}/icons/pi-terminal-icon.svg ${_orpi_app_icon_pngs})
# Pastel O1 助手品牌资源（带屏机 UI 的助手头像/空状态插图）。
# 三张图，按尺寸分工：
# - pastel-icon：应用图标（launcher / 任务栏 / 窗口标题栏）——线宽按 51~75px 显示尺寸
#   反推加粗、图形撑到 88%，细节在缩小前就砍掉；
# - pastel-logo：页面里的大尺寸镂空线稿（左栏 88dp、空状态 72dp）；
# - pastel-badge：官方圆形徽章，保留作素材与回退。
qt_add_resources(terminal_ui pastel PREFIX /pastel BASE qml/assets/pastel
    FILES qml/assets/pastel/pastel-logo.png qml/assets/pastel/pastel-badge.png
          qml/assets/pastel/pastel-icon.png qml/assets/pastel/pastel-head.svg)
qt_add_resources(terminal_ui tv_channels PREFIX /tv BASE ${ORPI_RESOURCES_DIR}/tv FILES ${ORPI_RESOURCES_DIR}/tv/china.json ${ORPI_RESOURCES_DIR}/tv/SOURCE.md)
qt_add_resources(terminal_ui ringtones PREFIX /ringtones BASE ${ORPI_RESOURCES_DIR}/ringtones
    FILES ${ORPI_RESOURCES_DIR}/ringtones/default-ringtone.mp3)
qt_add_resources(terminal_ui arkpets_sprites PREFIX /arkpets BASE ${ORPI_RESOURCES_DIR}/arkpets
    FILES ${ORPI_RESOURCES_DIR}/arkpets/amiya/idle.png ${ORPI_RESOURCES_DIR}/arkpets/amiya/walk.png
          ${ORPI_RESOURCES_DIR}/arkpets/amiya/interact.png ${ORPI_RESOURCES_DIR}/arkpets/amiya/sit.png
          ${ORPI_RESOURCES_DIR}/arkpets/amiya/sleep.png ${ORPI_RESOURCES_DIR}/arkpets/amiya/animations.json)
qt_add_shaders(terminal_ui cached_blur_shader PREFIX /shaders BASE qml/shaders
    GLSL "100 es,120,150" FILES qml/shaders/cached-blur.frag)
target_link_libraries(orange_pi_terminal PRIVATE terminal_core terminal_system terminal_ui viper-core Qt6::Widgets Qt6::QuickControls2 Qt6::OpenGL Qt6::WebEngineQuick)
if(TERMINAL_HAVE_QUICKTHEME_PRIVATE)
    target_link_libraries(orange_pi_terminal PRIVATE Qt6::QuickTemplates2Private)
    target_compile_definitions(orange_pi_terminal PRIVATE TERMINAL_HAVE_QUICKTHEME_PRIVATE)
endif()
# 语音是运行期依赖：构建主程序时一并产出 flite helper，避免"先起应用、后建 helper"
# 时 fliteReady 在进程内被缓存成不可用。
add_dependencies(orange_pi_terminal terminal_flite_zh hypervisord)
if(TERMINAL_REPAIR_AUDIT)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    target_link_libraries(orange_pi_terminal PRIVATE Qt6::Test)
    target_compile_definitions(orange_pi_terminal PRIVATE TERMINAL_REPAIR_AUDIT)
endif()
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../modules/example" "${CMAKE_CURRENT_BINARY_DIR}/modules/example")

endif()  # TERMINAL_BUILD_GUI（QML 模块安装）
if(TERMINAL_BUILD_GUI)
if(BUILD_TESTING)
    target_sources(orange_pi_terminal PRIVATE tests/GuiAudit.cpp)
    add_executable(arkpets_preview tests/arkpets_preview.cpp)
    target_link_libraries(arkpets_preview PRIVATE terminal_ui Qt6::QuickControls2)
    target_compile_definitions(arkpets_preview PRIVATE ARKPETS_PREVIEW_QML="${CMAKE_CURRENT_SOURCE_DIR}/tests/arkpets_preview.qml")
    add_executable(desktop_pet_test tests/desktop_pet_test.cpp)
    target_link_libraries(desktop_pet_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2 Qt6::Widgets)
    target_compile_definitions(desktop_pet_test PRIVATE ARKPETS_PREVIEW_QML="${CMAKE_CURRENT_SOURCE_DIR}/tests/arkpets_preview.qml")
    add_test(NAME arkpets_local_interaction COMMAND desktop_pet_test)
    add_executable(pet_manager_test tests/pet_manager_test.cpp)
    target_link_libraries(pet_manager_test PRIVATE terminal_ui terminal_system Qt6::Test Qt6::QuickControls2 Qt6::Widgets)
    target_compile_definitions(pet_manager_test PRIVATE ARKPETS_PREVIEW_QML="${CMAKE_CURRENT_SOURCE_DIR}/tests/arkpets_preview.qml")
    add_test(NAME arkpets_manager_material_list_detail COMMAND pet_manager_test)
    set_tests_properties(arkpets_manager_material_list_detail PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 45)
    set_tests_properties(arkpets_local_interaction PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_executable(text_formatter_test tests/text_formatter_test.cpp)
    target_include_directories(text_formatter_test PRIVATE src)
    target_link_libraries(text_formatter_test PRIVATE terminal_ui Qt6::Test)
    add_test(NAME text_editor_format_roundtrip COMMAND text_formatter_test)
    set_tests_properties(text_editor_format_roundtrip PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    target_include_directories(orange_pi_terminal PRIVATE tests)
    target_link_libraries(orange_pi_terminal PRIVATE Qt6::Test)
    target_compile_definitions(orange_pi_terminal PRIVATE TERMINAL_GUI_AUDIT)
    add_executable(pbr_aead_test tests/pbr_aead_test.cpp)
    target_link_libraries(pbr_aead_test PRIVATE terminal_protocol Qt6::Test)
    target_compile_definitions(pbr_aead_test PRIVATE
        VECTORS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../docs/pbr-secure-v1/vectors.json")
    add_test(NAME pbr_aead_envelope COMMAND pbr_aead_test)
    add_executable(pbr_session_test tests/pbr_session_test.cpp)
    target_link_libraries(pbr_session_test PRIVATE terminal_protocol Qt6::Test)
    add_test(NAME pbr_replay_and_dedup COMMAND pbr_session_test)
    add_executable(pbr_handshake_test tests/pbr_handshake_test.cpp)
    target_link_libraries(pbr_handshake_test PRIVATE terminal_protocol Qt6::Test)
    target_compile_definitions(pbr_handshake_test PRIVATE
        VECTORS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../docs/pbr-secure-v1/vectors.json")
    add_test(NAME pbr_handshake_derivation COMMAND pbr_handshake_test)
    add_executable(protocol_test tests/protocol_test.cpp)
    target_link_libraries(protocol_test PRIVATE terminal_protocol)
    add_test(NAME pibridge_protocol COMMAND protocol_test)
    # 桥板级 RFID 事件过滤：只接受桥板算好的 uid_index，拒绝旧 raw UID。
    # HostEventDetector 是带 Q_OBJECT 的头文件；显式列为源文件让 AUTOMOC 生成 moc。
    add_executable(rfid_event_test tests/rfid_event_test.cpp src/core/HostEventDetector.h)
    target_link_libraries(rfid_event_test PRIVATE terminal_protocol terminal_i18n Qt6::Test)
    add_test(NAME rfid_event_filter COMMAND rfid_event_test)
    # 桥板 UID 索引密钥下发命令：来源与字段形状（不记录密钥）。
    add_executable(rfid_key_test tests/rfid_key_test.cpp src/core/RfidKey.cpp)
    target_include_directories(rfid_key_test PRIVATE src)
    target_link_libraries(rfid_key_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME rfid_key_command COMMAND rfid_key_test)

    # 设备绑定 §4.5：ModuleDiscovery 的纯逻辑部分（wantedUids 过滤 / start-stop
    # 状态机 / 空集合立即 finished）。真实 BLE 广播与 mDNS 报文匹配不在单测里。
    add_executable(module_discovery_test tests/module_discovery_test.cpp
        src/net/ModuleDiscovery.cpp src/net/ModuleDiscovery.h)
    target_include_directories(module_discovery_test PRIVATE src)
    target_link_libraries(module_discovery_test PRIVATE Qt6::Test Qt6::Core Qt6::Network Qt6::Bluetooth)
    add_test(NAME module_discovery COMMAND module_discovery_test)
    set_tests_properties(module_discovery PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(slot_router_test tests/slot_router_test.cpp)
    target_link_libraries(slot_router_test PRIVATE terminal_routing)
    add_test(NAME pbr_slot_router COMMAND slot_router_test)
    add_executable(security_status_test tests/security_status_test.cpp)
    target_link_libraries(security_status_test PRIVATE terminal_core Qt6::Test)
    # terminal_core 把该宏设为 PRIVATE，测试要按同一条件编译身份相关用例，
    # 否则会出现"库里有身份、测试却跳过"的假阴性。
    if(TERMINAL_SECURITY_HAVE_MBEDTLS)
        target_compile_definitions(security_status_test PRIVATE TERMINAL_HAVE_MBEDTLS=1)
    endif()
    add_test(NAME pbr_security_status COMMAND security_status_test)
    # 双槽可行性模拟：一桥两槽时端侧的会话/路由回归。
    add_executable(two_slot_sim tests/two_slot_sim.cpp)
    target_link_libraries(two_slot_sim PRIVATE terminal_core)
    add_test(NAME two_slot_sim COMMAND two_slot_sim)
    set_tests_properties(two_slot_sim PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(trust_store_test tests/trust_store_test.cpp)
    target_link_libraries(trust_store_test PRIVATE terminal_security)
    add_test(NAME pbr_trust_store COMMAND trust_store_test)
    # UID 索引：KAT 用测试密钥提供者，独立于产品的默认失败关闭实现。
    add_executable(uid_index_test tests/uid_index_test.cpp
        src/protocol/uid_index.cpp tests/support/uid_index_key_fixed.cpp)
    target_include_directories(uid_index_test PRIVATE src)
    target_link_libraries(uid_index_test PRIVATE Qt6::Core)
    add_test(NAME pbr_uid_index COMMAND uid_index_test)
    # 产品当前只有 Z 的真实实现（uid_index_key.cpp）。这条用例改为验证
    # deriveUidIndex() 在密钥缺失时失败关闭：用测试替身控制"有/无密钥"两态。
    add_executable(uid_index_default_key_test tests/uid_index_default_key_test.cpp
        src/protocol/uid_index.cpp tests/support/uid_index_key_fixed.cpp)
    target_include_directories(uid_index_default_key_test PRIVATE src)
    target_link_libraries(uid_index_default_key_test PRIVATE Qt6::Core)
    add_test(NAME pbr_uid_index_fail_closed COMMAND uid_index_default_key_test)
    if(TERMINAL_SECURITY_HAVE_MBEDTLS)
        add_executable(host_identity_test tests/host_identity_test.cpp)
        target_link_libraries(host_identity_test PRIVATE terminal_security)
        add_test(NAME pbr_host_identity COMMAND host_identity_test)
    endif()
    add_executable(uid_index_key_test tests/uid_index_key_test.cpp)
    target_link_libraries(uid_index_key_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME uid_index_key_lifecycle COMMAND uid_index_key_test)
    add_executable(auth_service_test tests/auth_service_test.cpp)
    target_link_libraries(auth_service_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME user_pin_session COMMAND auth_service_test)
    add_executable(user_database_test tests/user_database_test.cpp)
    target_link_libraries(user_database_test PRIVATE terminal_security Qt6::Test)
    target_include_directories(user_database_test PRIVATE ${SQLCIPHER_INCLUDE_DIR})
    target_compile_definitions(user_database_test PRIVATE SQLITE_HAS_CODEC)
    add_test(NAME sqlcipher_user_isolation COMMAND user_database_test)
    add_executable(device_binding_test tests/device_binding_test.cpp)
    target_link_libraries(device_binding_test PRIVATE terminal_security Qt6::Test)
    target_include_directories(device_binding_test PRIVATE ${SQLCIPHER_INCLUDE_DIR})
    target_compile_definitions(device_binding_test PRIVATE SQLITE_HAS_CODEC)
    add_test(NAME device_binding COMMAND device_binding_test)
    # mtcli 模块数据入口的访问门控 fail-closed（§4）：真实启动 mtcli，确认
    # 没有已批准 deviceUid + module_instance 上下文时读写都被拒绝并返回鉴权失败。
    if(TARGET mtcli)
        add_executable(mtcli_binding_gate_test tests/mtcli_binding_gate_test.cpp)
        target_link_libraries(mtcli_binding_gate_test PRIVATE terminal_security Qt6::Test)
        target_compile_definitions(mtcli_binding_gate_test PRIVATE
            MTCLI_BIN="$<TARGET_FILE:mtcli>"
            MTCLI_MODULES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../modules")
        add_dependencies(mtcli_binding_gate_test mtcli)
        add_test(NAME mtcli_binding_fail_closed COMMAND mtcli_binding_gate_test)
        set_tests_properties(mtcli_binding_fail_closed PROPERTIES TIMEOUT 60)
    endif()
    add_executable(login_qml_test tests/login_qml_test.cpp)
    target_link_libraries(login_qml_test PRIVATE Qt6::Test Qt6::Quick Qt6::Qml Qt6::QuickControls2)
    target_compile_definitions(login_qml_test PRIVATE
        TERMINAL_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    # Theme/I18n 是 pragma Singleton，必须通过 qml module 注册，否则 I18n.t 是 undefined，
    # 组件照样"实例化成功"但每个绑定都报错 —— 那种测试是假绿。
    set(login_test_qml
        qml/Theme.qml qml/I18n.qml qml/CarText.qml qml/CarButton.qml qml/CarField.qml
        qml/MaterialIcon.qml qml/IconButton.qml qml/PinPad.qml qml/Avatar.qml
        qml/UserPicker.qml qml/LoginPage.qml qml/LockScreen.qml
        # 锁屏上的建号入口连带这几个组件，测试模块也要有一份，否则是 unknown type。
        qml/LockCreateUser.qml qml/RecoveryExport.qml qml/UsbDevicePicker.qml
        qml/RecoveryAckConfirm.qml qml/SurfaceCard.qml qml/M3Button.qml)
    set_source_files_properties(qml/Theme.qml qml/I18n.qml
        PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
    foreach(file IN LISTS login_test_qml)
        get_filename_component(alias "${file}" NAME)
        set_source_files_properties("${file}" PROPERTIES QT_RESOURCE_ALIAS "${alias}")
    endforeach()
    # 独立 URI，避免与 terminal_ui 共用输出目录（Qt 不允许两个模块同目录）。
    qt_add_qml_module(login_qml_test URI OrangePiTerminal.LoginTest VERSION 1.0
        RESOURCE_PREFIX /qt/qml OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/LoginTestQml"
        QML_FILES ${login_test_qml})
    add_test(NAME login_lock_user_pages COMMAND login_qml_test)
    set_tests_properties(login_lock_user_pages PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    add_executable(module_worker_ipc_test tests/module_worker_ipc_test.cpp)
    target_include_directories(module_worker_ipc_test PRIVATE src)
    target_compile_definitions(module_worker_ipc_test PRIVATE
        EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/modules")
    target_link_libraries(module_worker_ipc_test PRIVATE terminal_core Qt6::Test)
    add_dependencies(module_worker_ipc_test module_worker example_module)
    add_test(NAME worker_socket_ipc COMMAND module_worker_ipc_test)
    add_executable(module_worker_async_test tests/module_worker_async_test.cpp)
    target_include_directories(module_worker_async_test PRIVATE src)
    target_link_libraries(module_worker_async_test PRIVATE terminal_core Qt6::Test)
    add_dependencies(module_worker_async_test module_worker example_module)
    add_test(NAME module_worker_async COMMAND module_worker_async_test)
    add_executable(session_gate_test tests/session_gate_test.cpp)
    target_link_libraries(session_gate_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME session_gate_flow COMMAND session_gate_test)
    add_executable(onboarding_test tests/onboarding_test.cpp)
    target_include_directories(onboarding_test PRIVATE src)
    target_link_libraries(onboarding_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME onboarding_first_run COMMAND onboarding_test)
    set_tests_properties(onboarding_first_run PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(security_lock_test tests/security_lock_test.cpp)
    target_link_libraries(security_lock_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME security_lock_and_recovery COMMAND security_lock_test)
    add_executable(card_matcher_test tests/card_matcher_test.cpp)
    target_link_libraries(card_matcher_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME card_index_matching COMMAND card_matcher_test)
    # T-12 Pi 侧验收（§0.8.7）：未配对拒发、挑战-响应失败拒发、指纹不匹配拒绝。
    add_executable(module_data_api_test tests/module_data_api_test.cpp)
    target_link_libraries(module_data_api_test PRIVATE terminal_core terminal_security Qt6::Test)
    add_test(NAME module_data_api_scope COMMAND module_data_api_test)
    # 这条会建/删 SQLite 用户库；与其它数据类测试在 -j4 下并行时偶尔抢到锁
    # 报红（单独跑稳定 <1 s）。独占执行换确定性。
    set_tests_properties(module_data_api_scope PROPERTIES RUN_SERIAL TRUE)
    add_executable(data_schema_test tests/data_schema_test.cpp)
    target_link_libraries(data_schema_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME data_schema_contract COMMAND data_schema_test)
    add_executable(module_records_test tests/module_records_test.cpp)
    target_link_libraries(module_records_test PRIVATE terminal_core terminal_security Qt6::Test)
    add_test(NAME module_records_v3 COMMAND module_records_test)
    add_executable(module_manifest_test tests/module_manifest_test.cpp)
    target_link_libraries(module_manifest_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME module_manifest_v3 COMMAND module_manifest_test)
    # 助手「已连接模块」行的小胶囊：schema 解析 + 文案渲染 + 最新记录查询。
    add_executable(module_summary_test tests/module_summary_test.cpp)
    target_link_libraries(module_summary_test PRIVATE terminal_core terminal_security
                                                     terminal_i18n Qt6::Test)
    add_test(NAME module_summary_badges COMMAND module_summary_test)
    # 这几个用例会建 QGuiApplication，Linux 上默认走 xcb；无 DISPLAY 的构建机上
    # 直接 "could not connect to display" 崩掉。本来就不需要真窗口，统一 offscreen。
    set_tests_properties(module_summary_badges PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(module_records_bench tests/module_records_bench.cpp)
    target_link_libraries(module_records_bench PRIVATE terminal_core terminal_security Qt6::Core)
    add_executable(card_flow_test tests/card_flow_test.cpp)
    target_link_libraries(card_flow_test PRIVATE terminal_core terminal_security Qt6::Test)
    target_compile_definitions(card_flow_test PRIVATE
        TERMINAL_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    add_test(NAME card_selects_user_only COMMAND card_flow_test)
    add_executable(recovery_code_test tests/recovery_code_test.cpp)
    target_link_libraries(recovery_code_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME recovery_code_path COMMAND recovery_code_test)
    # 全量往返自检：灌假数据 → 备份 → 新库恢复 → 逐项比对。
    add_executable(backup_roundtrip_check tests/backup_roundtrip_check.cpp)
    target_link_libraries(backup_roundtrip_check PRIVATE terminal_security)
    add_test(NAME backup_full_snapshot_roundtrip COMMAND backup_roundtrip_check)
    add_executable(backup_test tests/backup_test.cpp)
    target_compile_definitions(backup_test PRIVATE
        TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/backup")
    target_link_libraries(backup_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME backup_restore_roundtrip COMMAND backup_test)
    add_executable(backup_job_test tests/backup_job_test.cpp)
    target_link_libraries(backup_job_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME backup_async_job COMMAND backup_job_test)

    add_executable(mqtt_broker_integration_test tests/mqtt_broker_integration_test.cpp)
    target_link_libraries(mqtt_broker_integration_test PRIVATE terminal_hypervisor Qt6::Test Qt6::Network)
    add_test(NAME mqtt_broker_integration COMMAND mqtt_broker_integration_test)
    set_tests_properties(mqtt_broker_integration PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(mqtt_client_test tests/mqtt_client_test.cpp)
    target_link_libraries(mqtt_client_test PRIVATE terminal_core Qt6::Test Qt6::Network)
    add_test(NAME mqtt_client COMMAND mqtt_client_test)
    # 纯协议单测，不应依赖桌面会话的 DISPLAY。
    set_tests_properties(mqtt_client PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(edge_pairing_test tests/edge_pairing_test.cpp)
    target_link_libraries(edge_pairing_test PRIVATE terminal_core_base Qt6::Test)
    add_test(NAME edge_pairing COMMAND edge_pairing_test)

    add_executable(edge_discovery_test tests/edge_discovery_test.cpp)
    target_link_libraries(edge_discovery_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME edge_discovery COMMAND edge_discovery_test)
    set_tests_properties(edge_discovery PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(demo_mode_test tests/demo_mode_test.cpp)
    target_link_libraries(demo_mode_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME demo_mode COMMAND demo_mode_test)
    set_tests_properties(demo_mode PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(l1out_client_test tests/l1out_client_test.cpp)
    target_link_libraries(l1out_client_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME l1out_client COMMAND l1out_client_test)
    set_tests_properties(l1out_client PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(privacy_settings_test tests/privacy_settings_test.cpp)
    target_link_libraries(privacy_settings_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME privacy_settings COMMAND privacy_settings_test)
    set_tests_properties(privacy_settings PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # 方案 §4.3 / docs 61：C++ INT8 推理必须与 ONNX Runtime 的参考输出对齐。
    add_executable(shared_student_model_test tests/shared_student_model_test.cpp)
    target_link_libraries(shared_student_model_test PRIVATE terminal_hypervisor Qt6::Test)
    target_compile_definitions(shared_student_model_test PRIVATE
        ORPI_MODELS_DIR="${ORPI_RESOURCES_DIR}/models/shared_student")
    add_test(NAME shared_student_model COMMAND shared_student_model_test)
    set_tests_properties(shared_student_model PROPERTIES LABELS unit)

    # 方案 §4.1 / §4.7：宿主侧的两个纯 Qt Core 回归点直接编进本 target，
    # 不额外拉 terminal_core（那样会把 QtQuick 与整个 core 依赖带进 daemon 测试）：
    #   - HypervisorRequestTable.h（请求 deadline / 迟到响应丢弃）；
    #   - NetworkGate + NetworkPolicy（advice 通道门控与 root 策略文件往返）。
    # 与 net_policy_test 用同一手法（见该 target 的源列表）。
    add_executable(hypervisor_test tests/hypervisor_test.cpp
        src/core/NetworkGate.cpp src/core/NetworkGate.h
        src/net/NetworkPolicy.cpp src/net/NetworkPolicy.h)
    target_link_libraries(hypervisor_test PRIVATE terminal_hypervisor Qt6::Test terminal_i18n)
    # §4.2 DB 只读直连：测试直接建一个 SQLCipher 用户库来喂 daemon。
    target_include_directories(hypervisor_test PRIVATE ${SQLCIPHER_INCLUDE_DIR})
    target_compile_definitions(hypervisor_test PRIVATE SQLITE_HAS_CODEC
        HYPERVISOR_RULES_FILE="${CMAKE_CURRENT_SOURCE_DIR}/config/hypervisor-rules.default.json")
    add_test(NAME hypervisor_skeleton COMMAND hypervisor_test)

    add_executable(hypervisor_perf_test tests/hypervisor_perf_test.cpp)
    target_link_libraries(hypervisor_perf_test PRIVATE terminal_hypervisor Qt6::Test)
    add_test(NAME hypervisor_perf COMMAND hypervisor_perf_test)
    set_tests_properties(hypervisor_perf PROPERTIES LABELS performance TIMEOUT 120)

    # 方案 §11.4 端内数据质量指标：拒收分类、原始字段拦截、subject 碰撞、k 分布。
    add_executable(hypervisor_quality_test tests/hypervisor_quality_test.cpp)
    target_link_libraries(hypervisor_quality_test PRIVATE terminal_hypervisor Qt6::Test)
    add_test(NAME hypervisor_quality COMMAND hypervisor_quality_test)
    set_tests_properties(hypervisor_quality PROPERTIES LABELS unit TIMEOUT 60)

    # 方案 §11.2 端侧性能预算：DB API p95、HV 常驻内存、headless 单进程内存。
    add_executable(performance_budget_test tests/performance_budget_test.cpp)
    target_link_libraries(performance_budget_test PRIVATE terminal_core_base
                          terminal_hypervisor Qt6::Test ${SQLCIPHER_LIBRARIES})
    target_include_directories(performance_budget_test PRIVATE ${SQLCIPHER_INCLUDE_DIR})
    # HV 常驻内存量的是真实 daemon 进程，因此要起 mt-hypervisor 并给它规则文件。
    target_compile_definitions(performance_budget_test PRIVATE
        HEADLESS_BINARY="$<TARGET_FILE:orange_pi_terminal_headless>"
        HYPERVISORD_PATH="$<TARGET_FILE:hypervisord>"
        HYPERVISOR_RULES_FILE="${CMAKE_CURRENT_SOURCE_DIR}/config/hypervisor-rules.default.json")
    add_dependencies(performance_budget_test orange_pi_terminal_headless hypervisord)
    add_test(NAME performance_budget COMMAND performance_budget_test)
    set_tests_properties(performance_budget PROPERTIES LABELS performance TIMEOUT 180
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # §11.1「72h 无崩溃 / 内存增长≤5%」与 §11.2「24h 崩溃 0 次」的可重复代理：
    # 默认 60 s 持续 IPC（≈660 次请求），断言 daemon 不退出、IPC 不断链、RSS 增长在
    # 5% 量级（x86 抖动另给 12 MiB 下限）。真机长时压测仍按 §11.1 单独跑。
    add_executable(hypervisor_soak_test tests/hypervisor_soak_test.cpp)
    target_link_libraries(hypervisor_soak_test PRIVATE terminal_hypervisor Qt6::Test Qt6::Network)
    target_compile_definitions(hypervisor_soak_test PRIVATE
        HYPERVISORD_PATH="$<TARGET_FILE:hypervisord>"
        HYPERVISOR_RULES_FILE="${CMAKE_CURRENT_SOURCE_DIR}/config/hypervisor-rules.default.json")
    add_dependencies(hypervisor_soak_test hypervisord)
    add_test(NAME hypervisor_soak COMMAND hypervisor_soak_test)
    set_tests_properties(hypervisor_soak PROPERTIES LABELS "performance;soak" TIMEOUT 180)

    # 方案 §4.3 文案生成：输入契约、子进程协议、四条校验、模板回退。
    # FetchBudget（有限超时/上限重试/流量上限）一直有产品代码在用，但从未注册到
    # CTest，等于零覆盖。补上。
    add_executable(fetch_budget_test tests/fetch_budget_test.cpp)
    target_link_libraries(fetch_budget_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME fetch_budget COMMAND fetch_budget_test)
    set_tests_properties(fetch_budget PROPERTIES LABELS unit TIMEOUT 120)
    add_executable(advice_text_writer_test tests/advice_text_writer_test.cpp)
    target_link_libraries(advice_text_writer_test PRIVATE terminal_hypervisor Qt6::Test)
    add_test(NAME advice_text_writer COMMAND advice_text_writer_test)
    set_tests_properties(advice_text_writer PROPERTIES LABELS unit TIMEOUT 120)

    # 方案 §4.3：trend-mlp 超时后排空管道 + request_id 关联，防「B 指标拿到 A 的分数」。
    add_executable(trend_model_client_test tests/trend_model_client_test.cpp)
    target_link_libraries(trend_model_client_test PRIVATE terminal_hypervisor Qt6::Test)
    add_test(NAME trend_model_client COMMAND trend_model_client_test)
    set_tests_properties(trend_model_client PROPERTIES LABELS unit TIMEOUT 120)

    # 方案 §4.2-3：最小二乘斜率（相对窗口起点的小时数 + 协方差形式，避免灾难性抵消）。
    add_executable(feature_store_slope_test tests/feature_store_slope_test.cpp)
    target_link_libraries(feature_store_slope_test PRIVATE terminal_hypervisor Qt6::Test)
    add_test(NAME feature_store_slope COMMAND feature_store_slope_test)
    set_tests_properties(feature_store_slope PROPERTIES LABELS unit TIMEOUT 60)

    # 方案 §11.1 无头验收：不渲染 QML、轮换 10 用户、10 个隔离库。
    add_executable(headless_rotation_test tests/headless_rotation_test.cpp)
    target_link_libraries(headless_rotation_test PRIVATE Qt6::Test Qt6::Core)
    target_compile_definitions(headless_rotation_test PRIVATE
        HEADLESS_BINARY="$<TARGET_FILE:orange_pi_terminal_headless>")
    add_dependencies(headless_rotation_test orange_pi_terminal_headless)
    add_test(NAME headless_rotation COMMAND headless_rotation_test)
    set_tests_properties(headless_rotation PROPERTIES LABELS functional TIMEOUT 240)

    # 方案 §0.1：多源 NTP + RTC 回退的 RTC 半边。
    add_executable(rtc_clock_test tests/rtc_clock_test.cpp)
    target_link_libraries(rtc_clock_test PRIVATE terminal_core_base Qt6::Test)
    add_test(NAME rtc_clock COMMAND rtc_clock_test)
    set_tests_properties(rtc_clock PROPERTIES LABELS unit TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(hypervisor_integration_test tests/hypervisor_integration_test.cpp)
    target_link_libraries(hypervisor_integration_test PRIVATE terminal_hypervisor Qt6::Test Qt6::Network)
    target_include_directories(hypervisor_integration_test PRIVATE ${SQLCIPHER_INCLUDE_DIR})
    target_compile_definitions(hypervisor_integration_test PRIVATE SQLITE_HAS_CODEC
        HYPERVISORD_PATH="${CMAKE_CURRENT_BINARY_DIR}/mt-hypervisor")
    add_dependencies(hypervisor_integration_test hypervisord)
    add_test(NAME hypervisor_ipc_integration COMMAND hypervisor_integration_test)
    set_tests_properties(hypervisor_ipc_integration PROPERTIES TIMEOUT 30)
    set_tests_properties(backup_async_job PROPERTIES TIMEOUT 60)
    add_executable(network_gate_test tests/network_gate_test.cpp)
    target_link_libraries(network_gate_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME network_master_switch COMMAND network_gate_test)
    add_executable(app_network_broker_test tests/app_network_broker_test.cpp)
    target_link_libraries(app_network_broker_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME module_network_broker_contract COMMAND app_network_broker_test)
    add_executable(file_daemon_test tests/file_daemon_test.cpp)
    target_compile_definitions(file_daemon_test PRIVATE
        FILE_DAEMON_BINARY="$<TARGET_FILE:orange-pi-file-daemon>")
    target_link_libraries(file_daemon_test PRIVATE terminal_core Qt6::Test)
    add_dependencies(file_daemon_test orange-pi-file-daemon)
    add_test(NAME file_daemon_contract COMMAND file_daemon_test)
    add_executable(net_policy_test tests/net_policy_test.cpp
        src/net/NetPolicy.cpp src/net/NetPolicy.h
        src/net/NetworkPolicy.cpp src/net/NetworkPolicy.h
        src/core/NetworkGate.cpp src/core/NetworkGate.h)
    target_include_directories(net_policy_test PRIVATE src)
    target_link_libraries(net_policy_test PRIVATE Qt6::Test Qt6::Core terminal_i18n)
    add_test(NAME net_policy_contract COMMAND net_policy_test)
    add_executable(public_network_test tests/public_network_test.cpp
        src/net/PublicNetwork.cpp src/net/PublicNetwork.h)
    target_include_directories(public_network_test PRIVATE src)
    target_link_libraries(public_network_test PRIVATE Qt6::Test Qt6::Core Qt6::Network)
    add_test(NAME public_network_contract COMMAND public_network_test)
    set_tests_properties(public_network_contract PROPERTIES TIMEOUT 30)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME module_devkit_sync_check
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../tools/sync_module_devkit.py --check)
    set_tests_properties(module_devkit_sync_check PROPERTIES TIMEOUT 30)
    # sdk_devkit_sync_check 已删除：它的目标 sdk/esp-firmware/module-devkit/ 随上游 #73
    # 一起去掉，工具本身也一并移除。module-devkit 的导出副本由上面那条 sync_module_devkit 管。
    add_test(NAME contracts_schema
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/contracts_test.py)
    set_tests_properties(contracts_schema PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME schema_tool_contract
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema_tool_test.py)
    set_tests_properties(schema_tool_contract PROPERTIES TIMEOUT 60)
    add_test(NAME module_install_helper_contract
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/test_module_install_helper.py)
    set_tests_properties(module_install_helper_contract PROPERTIES TIMEOUT 60)
    # 方案 §11.1「双网切换：WiFi 降级 30 s 内切有线」：用 PATH 注入的假
    # nmcli/ping/ip 覆盖 orpi-wifi-failover.sh 的全部分支，不需要真 NetworkManager。
    add_test(NAME wifi_failover
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/wifi_failover_test.py)
    set_tests_properties(wifi_failover PROPERTIES LABELS functional TIMEOUT 60)
    # 方案 v2.3(1) §5.2：status（retained）/ cmd / ack 三条主题的端到端验证。
    # 用假 broker（明文）跑真实 mt-hypervisor；生产仍强制 TLS。
    add_test(NAME mqtt_topics
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mqtt_topics_test.py
                $<TARGET_FILE:hypervisord>)
    set_tests_properties(mqtt_topics PROPERTIES LABELS functional TIMEOUT 120)
    add_executable(pogo_control_test tests/pogo_control_test.cpp)
    target_link_libraries(pogo_control_test PRIVATE terminal_transports terminal_protocol Qt6::Test Qt6::SerialPort util)
    add_test(NAME pbr_command_aead COMMAND pogo_control_test)
    set_tests_properties(pbr_command_aead PROPERTIES TIMEOUT 30)
    add_executable(network_policy_qml_test tests/network_policy_qml_test.cpp)
    target_link_libraries(network_policy_qml_test PRIVATE terminal_ui Qt6::Quick Qt6::Test)
    # terminal_ui 没有符号被测试直接引用；--as-needed 会把整个 QML 资源
    # 共享库丢掉，qrc:/qt/qml/OrangePiTerminal 就找不到。显式保留。
    target_link_options(network_policy_qml_test PRIVATE "-Wl,--no-as-needed")
    add_test(NAME network_policy_qml_page COMMAND network_policy_qml_test)
    set_tests_properties(network_policy_qml_page PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")

    add_executable(network_policy_controller_test tests/network_policy_controller_test.cpp)
    target_compile_definitions(network_policy_controller_test PRIVATE
        NET_POLICY_HELPER="$<TARGET_FILE:net_policy_helper>")
    target_link_libraries(network_policy_controller_test PRIVATE terminal_core Qt6::Test)
    add_dependencies(network_policy_controller_test net_policy_helper)
    add_test(NAME network_policy_controller COMMAND network_policy_controller_test)

    add_executable(test_runner_discovery_test tests/test_runner_discovery_test.cpp)
    target_compile_definitions(test_runner_discovery_test PRIVATE
        TEST_SOURCE_ROOT="${CMAKE_SOURCE_DIR}"
        TEST_BUILD_DIR="${CMAKE_BINARY_DIR}")
    target_link_libraries(test_runner_discovery_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME test_runner_discovery COMMAND test_runner_discovery_test)

    add_executable(net_policy_helper_test tests/net_policy_helper_test.cpp)
    target_compile_definitions(net_policy_helper_test PRIVATE
        NET_POLICY_HELPER="$<TARGET_FILE:net_policy_helper>")
    target_link_libraries(net_policy_helper_test PRIVATE Qt6::Test Qt6::Core)
    add_dependencies(net_policy_helper_test net_policy_helper)
    add_test(NAME net_policy_helper_contract COMMAND net_policy_helper_test)

    add_executable(proxy_integration_test tests/proxy_integration_test.cpp
        src/net/ProxyServer.cpp src/net/ProxyServer.h src/net/NetChannels.h
        src/net/PublicNetwork.cpp src/net/PublicNetwork.h
        src/net/NetworkPolicy.cpp src/net/NetworkPolicy.h)
    target_include_directories(proxy_integration_test PRIVATE src)
    target_link_libraries(proxy_integration_test PRIVATE Qt6::Test Qt6::Network terminal_i18n)
    target_compile_definitions(proxy_integration_test PRIVATE
        PROXY_BINARY="$<TARGET_FILE:network_proxy>")
    add_dependencies(proxy_integration_test network_proxy)
    add_test(NAME proxy_egress_contract COMMAND proxy_integration_test)
    set_tests_properties(proxy_egress_contract PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(power_status_test tests/power_status_test.cpp)
    target_link_libraries(power_status_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME power_status_semantics COMMAND power_status_test)
    add_executable(bridge_battery_test tests/bridge_battery_test.cpp)
    target_link_libraries(bridge_battery_test PRIVATE terminal_protocol Qt6::Test)
    add_test(NAME bridge_battery_telemetry COMMAND bridge_battery_test)
    add_executable(permission_matrix_test tests/permission_matrix_test.cpp)
    target_link_libraries(permission_matrix_test PRIVATE terminal_security Qt6::Test)
    add_test(NAME permission_mutual_exclusion COMMAND permission_matrix_test)

    # 任务能力令牌：前台/任务分离、代次推进、撤销、跨用户拒绝。只依赖 QtCore，
    # 直接编 .cpp，不引入 terminal_security 的加密依赖。
    add_executable(task_capability_test tests/task_capability_test.cpp
        src/security/TaskCapability.cpp src/security/TaskCapability.h)
    target_include_directories(task_capability_test PRIVATE src)
    target_link_libraries(task_capability_test PRIVATE Qt6::Test terminal_i18n)
    add_test(NAME task_capability COMMAND task_capability_test)
    set_tests_properties(task_capability PROPERTIES LABELS unit TIMEOUT 60)


    # 补测试：此前零测试的 6 个源文件（DiagnosticRunner 强依赖 QQuickWindow，
    # 且唯一不建窗口的分支直接 std::exit，无法在测试进程内断言，暂不测）。
    add_executable(performance_monitor_test tests/performance_monitor_test.cpp
        src/ui/PerformanceMonitor.cpp src/ui/PerformanceMonitor.h)
    target_include_directories(performance_monitor_test PRIVATE src)
    target_link_libraries(performance_monitor_test PRIVATE Qt6::Core Qt6::Test terminal_i18n)
    add_test(NAME performance_monitor_state_machine COMMAND performance_monitor_test)
    set_tests_properties(performance_monitor_state_machine PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(advice_async_worker_test tests/advice_async_worker_test.cpp)
    target_link_libraries(advice_async_worker_test PRIVATE terminal_hypervisor Qt6::Test)
    add_test(NAME advice_async_worker COMMAND advice_async_worker_test)
    set_tests_properties(advice_async_worker PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(terminal_options_test tests/terminal_options_test.cpp
        src/app/TerminalOptions.cpp src/app/TerminalOptions.h)
    target_include_directories(terminal_options_test PRIVATE src)
    target_link_libraries(terminal_options_test PRIVATE Qt6::Core Qt6::Test terminal_i18n)
    add_test(NAME terminal_options_parse COMMAND terminal_options_test)
    set_tests_properties(terminal_options_parse PROPERTIES LABELS unit TIMEOUT 15)

    add_executable(admin_initializer_test tests/admin_initializer_test.cpp
        src/app/AdminInitializer.cpp src/app/AdminInitializer.h
        src/app/TerminalOptions.cpp src/app/TerminalOptions.h)
    target_include_directories(admin_initializer_test PRIVATE src)
    target_link_libraries(admin_initializer_test PRIVATE terminal_security Qt6::Test terminal_i18n)
    add_test(NAME admin_initializer_first_run COMMAND admin_initializer_test)
    set_tests_properties(admin_initializer_first_run PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(developer_probe_test tests/developer_probe_test.cpp
        src/core/DeveloperProbe.cpp src/core/DeveloperProbe.h)
    target_include_directories(developer_probe_test PRIVATE src)
    target_link_libraries(developer_probe_test PRIVATE Qt6::Gui Qt6::Test terminal_i18n)
    add_test(NAME developer_probe_export COMMAND developer_probe_test)
    set_tests_properties(developer_probe_export PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(business_security_test tests/business_security_test.cpp)
    target_link_libraries(business_security_test PRIVATE
        terminal_transports terminal_protocol Qt6::Test Qt6::Network Qt6::Bluetooth)
    add_test(NAME business_data_security COMMAND business_security_test)
    add_executable(lane_gate_test tests/lane_gate_test.cpp)
    target_link_libraries(lane_gate_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME business_lane_gate COMMAND lane_gate_test)
    add_executable(module_advice_api_test tests/module_advice_api_test.cpp)
    target_link_libraries(module_advice_api_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME module_advice_api COMMAND module_advice_api_test)

    add_executable(tls_revocation_test tests/tls_revocation_test.cpp)
    target_link_libraries(tls_revocation_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME tls_revocation COMMAND tls_revocation_test)
    set_tests_properties(tls_revocation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # BlueZ 后端纯逻辑（地址归一化/过滤、ObjectManager 镜像、profile 名称映射、
    # 错误文案、ensurePaired 降级）与设置分类 key 顺序契约。
    add_executable(bluetooth_manager_test tests/bluetooth_manager_test.cpp)
    target_link_libraries(bluetooth_manager_test PRIVATE terminal_bluetooth Qt6::Test)
    target_compile_definitions(bluetooth_manager_test PRIVATE
        ORANGE_PI_QML_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    add_test(NAME bluetooth_manager COMMAND bluetooth_manager_test)
    set_tests_properties(bluetooth_manager PROPERTIES LABELS unit TIMEOUT 60)

    # 蓝牙设置页 QML：不可用态、设备列表、模块地址过滤、配对码/确认对话框、
    # 忘记二次确认。用 fake bluetoothManager 注入，不依赖系统 BlueZ。
    add_executable(bluetooth_settings_qml_test tests/bluetooth_settings_qml_test.cpp)
    target_link_libraries(bluetooth_settings_qml_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME bluetooth_settings_page COMMAND bluetooth_settings_qml_test)
    set_tests_properties(bluetooth_settings_page PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    # 设备绑定弹窗 QML 接线：待审批列表/允许/拒绝/失败保留、锁屏与访客兜底、
    # 冲突与访客提示弹窗的动作接线。fake session/connection/bindingUi，不依赖硬件。
    add_executable(device_binding_qml_test tests/device_binding_qml_test.cpp)
    target_link_libraries(device_binding_qml_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME device_binding_ui_gate COMMAND device_binding_qml_test)
    set_tests_properties(device_binding_ui_gate PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)

    add_executable(module_page_host_test tests/module_page_host_test.cpp)
    target_link_libraries(module_page_host_test PRIVATE terminal_core Qt6::Test Qt6::Qml Qt6::Quick)
    add_test(NAME module_page_engine_isolation COMMAND module_page_host_test)
    set_tests_properties(module_page_engine_isolation PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    # 建议入口回归（真实模块 QML + fake appAdvice）：点入口只展示已有建议/拉历史，
    # 不发起 advice 请求；只有显式点「提建议/生成建议」才请求，忙碌态正确复位。
    add_executable(module_advice_entry_test tests/module_advice_entry_test.cpp)
    target_link_libraries(module_advice_entry_test PRIVATE
        terminal_core Qt6::Test Qt6::Qml Qt6::Quick Qt6::QuickControls2)
    target_compile_definitions(module_advice_entry_test PRIVATE
        MODULE_SMART_PLANTER_QML_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../modules/smart-planter/qml/ModulePage.qml"
        MODULE_XIAOTIAN_QML_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../modules/xiaotian/qml/ModulePage.qml"
        MODULE_TEMPLATE_QML_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../module-devkit/template/qml/ModulePage.qml")
    add_test(NAME module_advice_entry COMMAND module_advice_entry_test)
    # 点击/动画断言对 CPU 抢占敏感，独占执行减少并行负载下的时序抖动。
    set_tests_properties(module_advice_entry PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 90
        RUN_SERIAL TRUE)
    add_executable(worker_isolation_test tests/worker_isolation_test.cpp)
    target_include_directories(worker_isolation_test PRIVATE src)
    target_compile_definitions(worker_isolation_test PRIVATE
        WORKER_UNIT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/packaging/orange-pi-worker@.service")
    target_link_libraries(worker_isolation_test PRIVATE terminal_core Qt6::Test)
    add_test(NAME worker_ipc_contract COMMAND worker_isolation_test)
    add_executable(runtime_test tests/runtime_test.cpp)
    add_executable(music_service_test tests/music_service_test.cpp
        src/net/ProxyServer.cpp src/net/ProxyServer.h
        src/net/PublicNetwork.cpp src/net/PublicNetwork.h
        src/net/NetworkPolicy.cpp src/net/NetworkPolicy.h)
    target_include_directories(music_service_test PRIVATE src)
    target_link_libraries(music_service_test PRIVATE terminal_music terminal_gate Qt6::Test Qt6::Network terminal_i18n)
    add_test(NAME music_native_api_requests COMMAND music_service_test)
    add_executable(music_seek_test tests/music_seek_test.cpp)
    target_include_directories(music_seek_test PRIVATE src)
    target_link_libraries(music_seek_test PRIVATE terminal_system terminal_music terminal_ui Qt6::Test Qt6::QuickControls2 Qt6::Multimedia)
    add_test(NAME music_http_seek_clock COMMAND music_seek_test)
    # Qt 6.4 的 GStreamer 后端在"本地单线程 HTTP 夹具 + 立即 seek"这条路径上会停在
    # QMediaPlayer::LoadingMedia（180 s 超时），同一份测试在 Qt 6.5 / ffmpeg 后端 19 s 通过。
    # 这里显式指定 ffmpeg 后端；目标机若只带 GStreamer 插件，删掉这一项或升级 Qt 即可。
    # 这条测试依赖真实播放时钟（本地 HTTP 夹具 + 立即 seek 的 1× 时钟校验），
    # 与 -j4 下的重负载用例并行会被 CPU 抢占拖到偶尔红（单独跑稳定 ~14 s）。
    # 独占执行换确定性。
    set_tests_properties(music_http_seek_clock PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_MEDIA_BACKEND=ffmpeg"
        TIMEOUT 180 RUN_SERIAL TRUE)
    target_link_libraries(runtime_test PRIVATE terminal_core terminal_system Qt6::Test)
    add_test(NAME runtime_models_state_files COMMAND runtime_test)
    add_executable(plugin_scale_test tests/plugin_scale_test.cpp)
    add_executable(startup_splash_test tests/startup_splash_test.cpp)
    target_link_libraries(startup_splash_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2 Qt6::Widgets)
    add_test(NAME startup_splash_lifecycle COMMAND startup_splash_test)
    add_executable(time_tools_test tests/time_tools_test.cpp)
    target_link_libraries(time_tools_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2 Qt6::Network)
    add_test(NAME time_tools_page COMMAND time_tools_test)
    add_executable(time_sync_client_test tests/time_sync_client_test.cpp
        src/ui/TimeSyncClient.cpp src/ui/TimeSyncClient.h)
    target_include_directories(time_sync_client_test PRIVATE src)
    target_link_libraries(time_sync_client_test PRIVATE terminal_gate Qt6::Test Qt6::Network)
    add_test(NAME time_sync_client_contract COMMAND time_sync_client_test)
    set_tests_properties(time_sync_client_contract PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    set_tests_properties(time_tools_page PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    # 诊断探针：SQLCipher 在 WebEngine 初始化前后的耗时对比（不是 ctest，手工跑）。
    add_executable(db_webengine_probe tests/db_webengine_probe.cpp)
    target_link_libraries(db_webengine_probe PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Quick
                          Qt6::WebEngineQuick Qt6::Concurrent ${SQLCIPHER_LIB} OpenSSL::Crypto)
    target_include_directories(db_webengine_probe PRIVATE ${SQLCIPHER_INCLUDE_DIR})
    # SQLCipher 的 sqlite3_key 声明受这个宏控制（见 docs 里 R-18 的记录）。
    target_compile_definitions(db_webengine_probe PRIVATE SQLITE_HAS_CODEC)

    add_executable(weather_tools_test tests/weather_tools_test.cpp)
    target_link_libraries(weather_tools_test PRIVATE terminal_ui terminal_gate Qt6::Test Qt6::QuickControls2 Qt6::Network)
    add_test(NAME weather_tools_page COMMAND weather_tools_test)
    set_tests_properties(weather_tools_page PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    # 天气纯函数（直接执行线上那份 WeatherMath.js）。之前只能手动 node 跑，
    # 没人记得就没人跑，所以注册进 ctest；没有 node 的机器自动跳过。
    find_program(WEATHER_NODE_EXECUTABLE NAMES node nodejs)
    if(WEATHER_NODE_EXECUTABLE)
        add_test(NAME weather_math_functions
                 COMMAND ${WEATHER_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/weather_math_test.cjs)
        set_tests_properties(weather_math_functions PROPERTIES LABELS "unit" TIMEOUT 60)
    else()
        message(STATUS "node not found: weather_math_functions test skipped")
    endif()
    # 时间纯函数（TimeMath.js：城市目录、12 小时制、偏移、节气）。同一个 node，
    # 之前只能手动跑，现在跟着 ctest 一起回归。
    if(WEATHER_NODE_EXECUTABLE)
        add_test(NAME time_math_functions
                 COMMAND ${WEATHER_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/time_math_test.cjs)
        set_tests_properties(time_math_functions PROPERTIES LABELS "unit" TIMEOUT 60)
    else()
        message(STATUS "node not found: time_math_functions test skipped")
    endif()
    # D 写：设备配对授权页渲染回归（信任库有记录时，已配对桥板必须出现）。
    # 见 tests/pairing_ui_test.cpp 文件头；修好 delegate 之前本用例是红的。
    add_executable(pairing_ui_test tests/pairing_ui_test.cpp)
    target_link_libraries(pairing_ui_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME pairing_ui_page COMMAND pairing_ui_test)
    set_tests_properties(pairing_ui_page PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    # 关于本机 →「开发者与感谢」名单页：入口存在、滑入、两个分段、关闭归位。
    add_executable(about_ui_test tests/about_ui_test.cpp)
    target_link_libraries(about_ui_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME about_credits_page COMMAND about_ui_test)
    # 与 hypervisor_soak / performance 等重负载用例并行时，软件渲染会被 CPU 抢占
    # 拖到超时（曾出现偶发红）。独占 4 s 换确定性。
    set_tests_properties(about_credits_page PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60
        RUN_SERIAL TRUE)
    # 应用卡片编辑模式：排序/持久化/取消恢复/恢复默认/模块置顶。
    add_executable(app_launcher_edit_test tests/app_launcher_edit_test.cpp)
    target_link_libraries(app_launcher_edit_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME app_layout_edit COMMAND app_launcher_edit_test)
    set_tests_properties(app_layout_edit PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    add_executable(browser_video_player_ui_test tests/browser_video_player_ui_test.cpp)
    target_link_libraries(browser_video_player_ui_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME browser_video_player_interface COMMAND browser_video_player_ui_test)
    set_tests_properties(browser_video_player_interface PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_executable(video_player_ui_test tests/video_player_ui_test.cpp)
    target_link_libraries(video_player_ui_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME media_video_player_interface COMMAND video_player_ui_test)
    set_tests_properties(media_video_player_interface PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_executable(tv_player_ui_test tests/tv_player_ui_test.cpp)
    target_link_libraries(tv_player_ui_test PRIVATE terminal_ui Qt6::Test Qt6::QuickControls2)
    add_test(NAME media_tv_player_interface COMMAND tv_player_ui_test)
    set_tests_properties(media_tv_player_interface PROPERTIES LABELS "interface"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    set_tests_properties(startup_splash_lifecycle PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    target_link_libraries(plugin_scale_test PRIVATE terminal_core Qt6::Test Qt6::Qml Qt6::Quick Qt6::Widgets)
    target_compile_definitions(plugin_scale_test PRIVATE PLUGIN_QML_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../modules/example/qml/ExamplePage.qml")
    add_test(NAME plugin_scale_geometry COMMAND plugin_scale_test)
    set_tests_properties(plugin_scale_geometry PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME arkpets_worker_safety COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/character_worker_test.py)
    set_tests_properties(arkpets_worker_safety PROPERTIES ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
    add_test(NAME arkpets_sprite_packing COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/pack_sprites_test.py)
    set_tests_properties(arkpets_sprite_packing PROPERTIES ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
    if(UNIX AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME shared_runtime_install
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/shared_runtime_install.py
                    ${CMAKE_COMMAND} ${CMAKE_CURRENT_BINARY_DIR} ${TERMINAL_LIBRARY_DIR})
        # 用 SDK Qt（非系统 Qt）构建时，安装树 ldd 会按系统 SONAME 解析到旧版 Qt，
        # 报 "version Qt_6.5 not found"。把构建时实际使用的 Qt 库目录传给测试，
        # 只影响外部依赖解析；项目自身的 $ORIGIN 重定位仍由脚本原样校验。
        get_target_property(_qt_core_location Qt6::Core IMPORTED_LOCATION)
        if(NOT _qt_core_location)
            get_target_property(_qt_core_location Qt6::Core IMPORTED_LOCATION_RELEASE)
        endif()
        set(_shared_runtime_ld_paths)
        if(_qt_core_location)
            get_filename_component(_qt_lib_dir "${_qt_core_location}" DIRECTORY)
            list(APPEND _shared_runtime_ld_paths "${_qt_lib_dir}")
        endif()
        # 本地解包的 SQLCipher 不在系统默认搜索路径；安装树 ldd 必须能找到它。
        if(SQLCIPHER_LIB)
            get_filename_component(_sqlcipher_lib_dir "${SQLCIPHER_LIB}" DIRECTORY)
            list(APPEND _shared_runtime_ld_paths "${_sqlcipher_lib_dir}")
        endif()
        if(_shared_runtime_ld_paths)
            list(JOIN _shared_runtime_ld_paths ":" _shared_runtime_ld_path)
            set_tests_properties(shared_runtime_install PROPERTIES
                ENVIRONMENT "LD_LIBRARY_PATH=${_shared_runtime_ld_path}")
        endif()
        # 安装树里的主程序要拉起 Qt Quick/offscreen 并加载 QML。与 headless_memory、
        # VLC 等重负载用例在 -j4 下并发时，脚本内部 15 s 的启动超时会被 CPU 抢占
        # 拖爆（2026-12-17 全量跑实测 17.3 s 超时失败；单独跑约 4 s 通过）。与
        # UI 审计、signed_package_integration 一样独占执行，保留所有断言。
        set_tests_properties(shared_runtime_install PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    endif()
    find_program(XVFB_RUN xvfb-run)
    if(NOT CMAKE_CROSSCOMPILING)
        if(XVFB_RUN)
            # UI audit needs an isolated admin profile; without it the app stops
            # at the login screen and every interaction assertion is meaningless.
            add_test(NAME ui_responsive_touch COMMAND ${XVFB_RUN} -a -s "-screen 0 2200x1800x24"
                ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_ui_audit.py
                $<TARGET_FILE:orange_pi_terminal> ${CMAKE_CURRENT_BINARY_DIR}/ui-audit)
            add_test(NAME ui_highdpi_touch COMMAND ${CMAKE_COMMAND} -E env QT_SCALE_FACTOR=1.5
                ${XVFB_RUN} -a -s "-screen 0 3200x2400x24"
                ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_ui_audit.py
                $<TARGET_FILE:orange_pi_terminal> ${CMAKE_CURRENT_BINARY_DIR}/ui-audit-hidpi)
            # 两个 UI 审计各自起 xvfb + 真实窗口 + GL/FBO，单独跑稳定（约 51 s），
            # 与 -j4 下的重负载用例并行时会因 CPU 抢占出现时序抖动（图标异步加载、
            # 模糊缓存发布）。与 signed_package_integration 一样串行执行。
            set_tests_properties(ui_responsive_touch ui_highdpi_touch PROPERTIES
                TIMEOUT 300 RUN_SERIAL TRUE)  # 脚本内层超时 240s，外层必须更大，否则先被 CTest 杀掉
            # 历史上的 Qt 6.4.x 在 --ui-audit 多尺寸 resize 后会崩在
            # QQuickLayout::effectiveSizePolicy_helper（Qt 6.5 修复），旧构建因此
            # 返回 77 跳过。项目已整体迁移到 Qt 6.5.3，保留 SKIP_RETURN_CODE 只是
            # 为了让旧的 6.4 环境仍能被识别为「跳过」而不是「失败」。
            set_tests_properties(ui_responsive_touch ui_highdpi_touch PROPERTIES
                SKIP_RETURN_CODE 77
                ENVIRONMENT "TERMINAL_QT_VERSION=${Qt6_VERSION}")
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/perf/headless_memory.sh")
        add_test(NAME headless_memory
                 COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/../tools/perf/headless_memory.sh $<TARGET_FILE:orange_pi_terminal_headless>)
        set_tests_properties(headless_memory PROPERTIES LABELS perf TIMEOUT 600)
    endif()
    add_test(NAME signed_package_integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_integration.py ${CMAKE_CURRENT_BINARY_DIR})
        # GUI 集成用例会起 xvfb + WebEngine，和其他用例并行时会被 CPU 抢占导致 ui-test
        # 在 7 s 内跑不完（退出码 3）；这里禁止它与别人并行。
        set_tests_properties(signed_package_integration PROPERTIES TIMEOUT 260 RUN_SERIAL TRUE)
    endif()
endif()
# KDF 子进程：把 600k 次 PBKDF2 挪出主线程（进程隔离，避免 SQLite/OpenSSL
endif()  # TERMINAL_BUILD_GUI（GUI 测试）
# 的进程级全局状态跨线程自锁）。主进程用 applicationDirPath()/terminal_kdf_worker 找它。
add_executable(terminal_kdf_worker src/security/kdf_worker_main.cpp)
target_link_libraries(terminal_kdf_worker PRIVATE terminal_security)
# v19：KDF worker 由主程序 exec，必须和主程序一样带 RUNPATH；
# 否则安装后缺 libQt6Core，解锁时 worker exit 127、界面卡在"正在解锁"。
set_target_properties(terminal_kdf_worker PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    BUILD_RPATH_USE_ORIGIN TRUE
    INSTALL_RPATH "$ORIGIN/${TERMINAL_LIBRARY_FROM_BIN}"
    INSTALL_RPATH_USE_LINK_PATH TRUE)

if(TERMINAL_BUILD_GUI)
install(TARGETS orange_pi_terminal RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT TerminalRuntime)
endif()  # TERMINAL_BUILD_GUI（主程序安装）
# headless 与 mtcli 不依赖 GUI：GUI=OFF 的构建也要安装。
install(TARGETS orange_pi_terminal_headless RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT TerminalRuntime)
install(TARGETS hypervisord RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/orange-pi-terminal
        COMPONENT TerminalRuntime)
install(FILES config/hypervisor-rules.default.json
        DESTINATION share/orange-pi-terminal COMPONENT TerminalRuntime)
# 方案 §4.3 / docs 61：端侧只部署 INT8 shared student（19 MB），FP32 留在模型仓。
install(FILES ${ORPI_RESOURCES_DIR}/models/shared_student/shared_student_int8.orpi
              ${ORPI_RESOURCES_DIR}/models/shared_student/head_generic.orpi
              ${ORPI_RESOURCES_DIR}/models/shared_student/reference.json
        DESTINATION share/orange-pi-terminal/models/shared_student COMPONENT TerminalRuntime)
install(FILES packaging/mt-hypervisor.socket packaging/mt-hypervisor.service
        DESTINATION share/orange-pi-terminal/systemd COMPONENT TerminalRuntime)
install(FILES packaging/mt-hypervisor.sysusers.conf
        DESTINATION share/orange-pi-terminal/systemd COMPONENT TerminalRuntime)
# 用户级 hypervisord.user.{service,socket} 已删除：系统级统一用 mt-hypervisor.{service,socket}。
# 旧机器升级后 systemctl --user 里可能还剩一个失效单元（指向已删文件），属已知残留，
# 不在安装脚本里主动 disable —— 用户数据/状态不归打包管。
# T-11：worker 二进制必须安装，否则 systemd unit 永远起不来，
# 产品只能走 QProcess 降级路径（无隔离）。
install(TARGETS module_worker RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/orange-pi-terminal
        COMPONENT TerminalRuntime)
# systemd 单元随安装包提供；安装到系统目录需用户执行一次 sudo。
install(FILES packaging/orange-pi-worker@.service
        DESTINATION share/orange-pi-terminal/systemd COMPONENT TerminalRuntime)
# 出站代理必须随包安装：主进程把它当子进程拉起，四条网络栈也都指向它。
# 缺了它 = 所有外网请求失败（fail-closed），不是"降级"。
install(TARGETS network_proxy RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT TerminalRuntime)
install(TARGETS orange-pi-file-daemon RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT TerminalRuntime)
install(FILES packaging/orange-pi-file-daemon.service
        DESTINATION share/orange-pi-terminal/systemd COMPONENT TerminalRuntime)
install(TARGETS terminal_kdf_worker RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT TerminalRuntime)
install(FILES packaging/orange-pi-net-proxy.service
        DESTINATION share/orange-pi-terminal/systemd COMPONENT TerminalRuntime)
# net-egress.sh 是要被 root 直接执行的脚本：install(FILES) 会把它装成 0644，
# 文档里的 `sudo …/net-egress.sh install <cgroup>` 就会 Permission denied。
# 统一落在 /opt/orange-pi-terminal/libexec/orange-pi-terminal，与 systemd
# 单元/ExecStart 引用的是同一路径（旧的 share/.../systemd 落点不再使用）。
# 终端用户解析、net-proxy 目录准备与 egress 启动包装脚本也一并安装。
install(PROGRAMS packaging/net-egress.sh
        packaging/orpi-terminal-user.sh
        packaging/net-proxy-prepare.sh
        packaging/orpi-egress-start.sh
        packaging/orpi-wifi-failover.sh
        DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/orange-pi-terminal COMPONENT TerminalRuntime)
install(PROGRAMS packaging/gen-egress-ports.py
        DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/orange-pi-terminal
        RENAME orpi-gen-egress-ports.py COMPONENT TerminalRuntime)
install(FILES packaging/redact-dict.txt
        DESTINATION share/orange-pi-terminal COMPONENT TerminalRuntime)
install(TARGETS net_policy_helper RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/orange-pi-terminal
        COMPONENT TerminalRuntime)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/com.orangepi.terminal.network-policy.policy"
        DESTINATION share/polkit-1/actions COMPONENT TerminalRuntime)
if(TERMINAL_BUILD_GUI)
install(TARGETS terminal_music terminal_system terminal_ui terminal_i18n terminal_bluetooth LIBRARY DESTINATION ${TERMINAL_LIBRARY_DIR} COMPONENT TerminalRuntime)
install(FILES music_api/server.cjs music_api/package.json music_api/package-lock.json DESTINATION libexec/orange-pi-terminal/music-api)
install(DIRECTORY music_api/node_modules/ DESTINATION libexec/orange-pi-terminal/music-api/node_modules OPTIONAL)
endif()  # TERMINAL_BUILD_GUI（GUI 库/音乐 API 安装）
install(FILES tools/package_tool.py DESTINATION libexec/orange-pi-terminal)
# 模块安装 helper：宿主验证签名包后通过 pkexec 调用，写入系统只读模块根。
install(PROGRAMS tools/module_install_helper.py DESTINATION libexec/orange-pi-terminal)
if(TERMINAL_BUILD_GUI)
install(FILES tools/arkpets/character_worker.py tools/arkpets/pack_sprites.py
    tools/arkpets/ExportSprites.java tools/arkpets/runtime-lock.json
    DESTINATION libexec/orange-pi-terminal/arkpets COMPONENT TerminalRuntime)
install(FILES ${ORPI_RESOURCES_DIR}/arkpets/NOTICE.md ${ORPI_RESOURCES_DIR}/arkpets/ARK-MODELS-NOTICE.md
    ${ORPI_RESOURCES_DIR}/arkpets/SPINE-RUNTIMES-LICENSE.txt ${ORPI_RESOURCES_DIR}/arkpets/SOURCES.json
    DESTINATION share/orange-pi-terminal/licenses/arkpets COMPONENT TerminalRuntime)
endif()  # TERMINAL_BUILD_GUI（桌宠资源安装）
install(FILES config/product.example.json DESTINATION share/orange-pi-terminal RENAME product.example.json)
install(FILES config/product.ble.example.json config/product.ble-hotspot-package.example.json config/product.lan.example.json DESTINATION share/orange-pi-terminal/examples)
install(FILES config/environment.example DESTINATION share/orange-pi-terminal)
# 应用图标：装到 hicolor 主题目录，桌面环境据此在应用列表/任务栏显示。
# 尺寸取自 resources/icons/png/（16~512），另外装一份 scalable SVG。
foreach(_orpi_icon_size 16 24 32 48 64 96 128 256 512)
    install(FILES ${ORPI_RESOURCES_DIR}/icons/png/pi-terminal-icon-${_orpi_icon_size}.png
        DESTINATION share/icons/hicolor/${_orpi_icon_size}x${_orpi_icon_size}/apps
        RENAME orange-pi-terminal.png
        COMPONENT TerminalRuntime)
endforeach()
install(FILES ${ORPI_RESOURCES_DIR}/icons/pi-terminal-icon.svg
    DESTINATION share/icons/hicolor/scalable/apps
    RENAME orange-pi-terminal.svg
    COMPONENT TerminalRuntime)
install(FILES ${ORPI_RESOURCES_DIR}/icons/README.txt ${ORPI_RESOURCES_DIR}/icons/pi-terminal-icon-1024.png
    DESTINATION share/orange-pi-terminal/icons COMPONENT TerminalRuntime)
# 桌面入口：之前只有 deb 打包会装它；cmake --install 的机器在应用列表/任务栏里没有入口。
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/orange-pi-terminal.desktop
    DESTINATION share/applications COMPONENT TerminalRuntime)
# 图标缓存不刷新时，桌面环境可能仍按旧缓存找不到图标名（表现为占位图）。
install(CODE "execute_process(COMMAND gtk-update-icon-cache -f -t \"\$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/share/icons/hicolor\" ERROR_QUIET)")
install(CODE "execute_process(COMMAND update-desktop-database -q \"\$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/share/applications\" ERROR_QUIET)")
install(FILES qml/icons/LICENSE qml/icons/NOTICE DESTINATION share/orange-pi-terminal/licenses/material-icons)
install(FILES ../third_party/Viper-Browser/LICENSE ../third_party/Viper-Browser/README.md
    DESTINATION share/orange-pi-terminal/licenses/viper-browser COMPONENT TerminalRuntime)
install(FILES ../third_party/vlc/README.md ../third_party/vlc/VlcVideoItem.h
    ../third_party/vlc/VlcVideoItem.cpp ../third_party/vlc/CMakeLists.txt
    DESTINATION share/orange-pi-terminal/source/vlc COMPONENT TerminalRuntime)
install(DIRECTORY ../third_party/Viper-Browser/
    DESTINATION share/orange-pi-terminal/source/Viper-Browser
    COMPONENT TerminalRuntime PATTERN ".git" EXCLUDE)
install(DIRECTORY ../third_party/sqlite-amalgamation/
    DESTINATION share/orange-pi-terminal/third-party/sqlite-amalgamation
    COMPONENT TerminalRuntime FILES_MATCHING PATTERN "sqlite3.c" PATTERN "sqlite3.h")
install(FILES qml/icons/material/NOTICE qml/icons/material/SOURCES.json DESTINATION share/orange-pi-terminal/licenses/material-icons/round)
install(FILES ${ORPI_RESOURCES_DIR}/ringtones/NOTICE.md DESTINATION share/orange-pi-terminal/licenses/ringtones)
install(FILES ${ORPI_RESOURCES_DIR}/fonts/OFL.txt ${ORPI_RESOURCES_DIR}/fonts/TRADEMARKS.md DESTINATION share/orange-pi-terminal/licenses/google-sans)
install(FILES ${ORPI_RESOURCES_DIR}/pinyin/LICENSE ${ORPI_RESOURCES_DIR}/pinyin/AUTHORS ${ORPI_RESOURCES_DIR}/pinyin/PYPINYIN-LICENSE ${ORPI_RESOURCES_DIR}/pinyin/SOURCES.md DESTINATION share/orange-pi-terminal/licenses/pinyin)
install(TARGETS pi_module_sdk EXPORT OrangePiModuleSDKTargets)
install(EXPORT OrangePiModuleSDKTargets NAMESPACE OrangePi:: DESTINATION lib/cmake/OrangePiModuleSDK)
install(FILES cmake/OrangePiModuleSDKConfig.cmake DESTINATION lib/cmake/OrangePiModuleSDK)
# 只装 C ABI 头。曾经的 IModulePlugin.h（C++ 纯虚接口）从未被宿主 include，
# 却随 SDK 一起发给模块作者，照它写必然加载失败，已删除。
install(FILES src/modules/api/pi_module_api.h DESTINATION include/orange-pi-terminal)

# 目标板（Pi 3B / aarch64）比开发机慢数倍：KDF 600k 每次约 6 s，QML 场景启动也慢，
# 而各测试的 TIMEOUT 是按 x86 调过的。这里按架构整体放宽，避免"功能通过、被超时判红"。
# 可用 -DTERMINAL_TEST_TIMEOUT_SCALE=1 还原。
if(BUILD_TESTING AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm")
    set(TERMINAL_TEST_TIMEOUT_SCALE 4 CACHE STRING "目标板测试超时倍数")
    if(TERMINAL_TEST_TIMEOUT_SCALE GREATER 1)
        get_property(_orpi_tests DIRECTORY PROPERTY TESTS)
        foreach(_t IN LISTS _orpi_tests)
            get_test_property("${_t}" TIMEOUT _to)
            if(_to)
                math(EXPR _scaled "${_to} * ${TERMINAL_TEST_TIMEOUT_SCALE}")
                set_tests_properties("${_t}" PROPERTIES TIMEOUT "${_scaled}")
            endif()
        endforeach()
        message(STATUS "tests: aarch64 超时 ×${TERMINAL_TEST_TIMEOUT_SCALE}")
    endif()
endif()

# tests/ 默认不进安装树：tests/media/ 的 1080p 回归片约 18 MB，只给人工验播放适配，
# 装到目标机没有意义。debian/stage-deb.sh 另有 find -name '*.mp4' -delete 兜底。

# 方案 §4.3：端侧文案模型（完整版/裁剪版）与子进程后端
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/models/advice/
        DESTINATION share/orange-pi-terminal/models/advice-270m
        OPTIONAL)
install(PROGRAMS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/advice_backend.py
        DESTINATION libexec/orange-pi-terminal
        RENAME advice-270m)
# 方案 §4.3 增强路径：trend-mlp 子进程（缺 onnx 产物时后端自报 ok=false）。
install(PROGRAMS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/trend_model_backend.py
        DESTINATION libexec/orange-pi-terminal
        RENAME trend-mlp)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/models/trend-mlp.onnx
        DESTINATION share/orange-pi-terminal/models
        OPTIONAL)
# USE_SOURCE_PERMISSIONS 不能省：install(DIRECTORY) 默认把文件装成 0644，
# 而 llama-cli 必须在目标机上可执行，否则 advice-270m 的两条推理路径全断
# （llama-server 不存在就当常驻不可用，再调 llama-cli 又报权限不够），
# 模型层会静默退化到规则模板。
# 推理引擎按**目标架构**选择：Pi 3B/A64/Rock64 是 aarch64，x86-64 嵌入式设备
# 走 llama-x86_64。两者目录结构一致（llama-server + llama-cli + 同名 .so），
# 运行时 advice_backend.py 只认 libexec/orange-pi-terminal/llama/，不关心来源。
# 不能用宿主机架构判断——交叉编译时 CMAKE_SYSTEM_PROCESSOR 是目标架构，正好。
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(ORPI_LLAMA_ENGINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/llama-aarch64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|x64)$")
    set(ORPI_LLAMA_ENGINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/llama-x86_64")
else()
    # 其它架构（armv7/riscv）暂未提供预编译引擎：留空，模型层自动降级到规则模板。
    set(ORPI_LLAMA_ENGINE_DIR "")
endif()
if(ORPI_LLAMA_ENGINE_DIR AND EXISTS "${ORPI_LLAMA_ENGINE_DIR}")
    message(STATUS "llama 推理引擎：${ORPI_LLAMA_ENGINE_DIR}")
    install(DIRECTORY ${ORPI_LLAMA_ENGINE_DIR}/
            DESTINATION libexec/orange-pi-terminal/llama
            USE_SOURCE_PERMISSIONS
            OPTIONAL)
else()
    message(STATUS "llama 推理引擎：目标架构 ${CMAKE_SYSTEM_PROCESSOR} 无预编译产物，文案层将降级到规则模板")
endif()
