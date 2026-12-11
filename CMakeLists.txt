cmake_minimum_required(VERSION 3.20)
project(anoa LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# `anoa terminal` (POSIX only: termios, SIGWINCH).
set(TERMINAL src/terminal/term.cpp src/terminal/input.cpp src/terminal/render.cpp src/terminal/viewer.cpp)

# `anoa cookies import` / `--import`: reads other browsers' cookie stores.
set(IMPORT src/import/cookies_import.cpp src/import/chrome_crypt.cpp src/import/crypto.cpp)

set(CORE src/main.cpp src/launch.cpp src/cdp.cpp src/tab.cpp src/server.cpp src/agent/transport.cpp src/agent/selftest.cpp src/agent/cli.cpp src/agent/help.cpp src/mcp/tools.cpp src/mcp/server.cpp ${IMPORT})

if(APPLE)
  enable_language(OBJCXX)
  set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0)
  add_executable(anoa ${CORE} ${TERMINAL} src/platform/mac.mm)
  set_source_files_properties(src/platform/mac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_link_libraries(anoa "-framework AppKit" "-framework WebKit" "-framework Network" z)
  target_link_options(anoa PRIVATE $<$<CONFIG:Release>:-Wl,-dead_strip -Wl,-x -Wl,-S>)

elseif(UNIX)
  # Linux / BSD: GTK3 + WebKitGTK (4.1 = libsoup3; 4.0 as fallback for older distros)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(WEBKIT IMPORTED_TARGET webkit2gtk-4.1)
  if(NOT WEBKIT_FOUND)
    pkg_check_modules(WEBKIT REQUIRED IMPORTED_TARGET webkit2gtk-4.0)
  endif()
  pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk+-3.0)
  find_package(Threads REQUIRED)
  find_package(ZLIB REQUIRED)
  add_executable(anoa ${CORE} ${TERMINAL} src/platform/gtk.cpp)
  target_link_libraries(anoa PkgConfig::WEBKIT PkgConfig::GTK Threads::Threads ZLIB::ZLIB)
  target_link_options(anoa PRIVATE $<$<CONFIG:Release>:-s -Wl,--gc-sections>)
  target_compile_options(anoa PRIVATE $<$<CONFIG:Release>:-ffunction-sections -fdata-sections>)

elseif(WIN32)
  # Windows: WebView2 is Chromium, so CDP is native; the engine serves its endpoint in front of WebView2's
  # (tab registry, Target.createTarget, /mcp) and shares the agent CLI and MCP code. Console subsystem so the
  # CLI prints; static CRT + static WebView2 loader = one .exe.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  set(WV2_VERSION 1.0.2903.40)
  set(WV2_DIR ${CMAKE_BINARY_DIR}/webview2)
  if(NOT EXISTS ${WV2_DIR}/build/native/include/WebView2.h)
    file(DOWNLOAD https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${WV2_VERSION} ${CMAKE_BINARY_DIR}/webview2.zip)
    file(ARCHIVE_EXTRACT INPUT ${CMAKE_BINARY_DIR}/webview2.zip DESTINATION ${WV2_DIR})
  endif()
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(WV2_ARCH x64)
  else()
    set(WV2_ARCH x86)
  endif()
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64")
    set(WV2_ARCH arm64)
  endif()
  add_executable(anoa src/main.cpp src/launch.cpp src/cdp.cpp src/tab.cpp src/agent/transport.cpp src/agent/cli.cpp src/agent/help.cpp
                 src/mcp/tools.cpp src/mcp/server.cpp src/platform/win.cpp ${IMPORT})
  target_include_directories(anoa PRIVATE ${WV2_DIR}/build/native/include)
  target_link_libraries(anoa ${WV2_DIR}/build/native/${WV2_ARCH}/WebView2LoaderStatic.lib ws2_32 shlwapi version ole32 shell32 user32 crypt32 bcrypt)
  target_compile_definitions(anoa PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(anoa PRIVATE /utf-8 /bigobj)
endif()

# SQLite, vendored (amalgamation 3.55.0, third_party/sqlite) so reading Firefox and Chrome cookie stores needs no system
# library on any OS. The only C in the tree; made after the platform block so MSVC gives it the same static CRT.
enable_language(C)
add_library(anoa_sqlite STATIC third_party/sqlite/sqlite3.c)
target_compile_definitions(anoa_sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0 SQLITE_DEFAULT_MEMSTATUS=0)
if(UNIX AND NOT APPLE)
  target_link_libraries(anoa_sqlite PRIVATE Threads::Threads)
endif()
target_link_libraries(anoa anoa_sqlite)

# Unit tests of the terminal viewer's pure parts (input parser, renderers, PNG decoder, cell map):
#   cmake --build build --target terminal-unit && ./build/terminal-unit
if(UNIX AND EXISTS ${CMAKE_SOURCE_DIR}/test/terminal_unit.cpp)
  add_executable(terminal-unit EXCLUDE_FROM_ALL test/terminal_unit.cpp src/terminal/input.cpp src/terminal/render.cpp)
  target_include_directories(terminal-unit PRIVATE src/terminal)
  if(APPLE)
    target_link_libraries(terminal-unit z)
  else()
    target_link_libraries(terminal-unit ZLIB::ZLIB)
  endif()
endif()

# Unit tests of the cookie importer's decoders (Chrome v10 + hash prefix, Firefox, Safari binarycookies, the crypto):
#   cmake --build build --target import-unit && ./build/import-unit
if(EXISTS ${CMAKE_SOURCE_DIR}/test/import_unit.cpp)
  add_executable(import-unit EXCLUDE_FROM_ALL test/import_unit.cpp ${IMPORT})
  target_link_libraries(import-unit anoa_sqlite)
  if(WIN32)
    target_link_libraries(import-unit crypt32 bcrypt)
  endif()
endif()
