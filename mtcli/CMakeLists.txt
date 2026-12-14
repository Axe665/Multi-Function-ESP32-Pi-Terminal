# mtcli — 纯文本命令行（无 QML/Quick/WebEngine/VLC）
# 由 pi_terminal/CMakeLists.txt 在 TERMINAL_BUILD_CLI=ON 时引入。

set(MTCLI_SOURCES
    src/main.cpp
    src/demo.cpp
    src/edge.cpp
)

qt_add_executable(mtcli ${MTCLI_SOURCES})
target_include_directories(mtcli PRIVATE src)
target_link_libraries(mtcli PRIVATE terminal_core_base Qt6::Core Qt6::Network)
target_compile_options(mtcli PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(mtcli PRIVATE
    MTCLI_MODULES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../modules")

install(TARGETS mtcli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT TerminalRuntime)

if(BUILD_TESTING)
    add_test(NAME mtcli_smoke
             COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke.sh $<TARGET_FILE:mtcli>)
endif()
