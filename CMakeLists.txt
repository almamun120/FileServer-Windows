cmake_minimum_required(VERSION 3.21)
project(FileServerWin LANGUAGES CXX)
if(WIN32)
  enable_language(RC)
endif()

set(APP_VERSION "1.0.0" CACHE STRING "Application version (the CI passes the release version)")
option(BUILD_GUI "Build the Qt desktop app" ON)
option(BUILD_CLI "Build the headless test server" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
  add_compile_options(/utf-8 /W3 /permissive-)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# ---- server core: no Qt, no third-party libraries ------------------------------------------
add_library(fscore STATIC
  src/core/util.cpp
  src/core/http.cpp
  src/core/zip.cpp
  src/core/platform.cpp
  src/core/fileservice.cpp)
target_include_directories(fscore PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(fscore PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(fscore PUBLIC ws2_32 mpr shell32 ole32 advapi32)
endif()

if(BUILD_CLI)
  add_executable(FileServerCli tools/cli_main.cpp)
  target_link_libraries(FileServerCli PRIVATE fscore)
endif()

# ---- Qt desktop app -------------------------------------------------------------------------
if(BUILD_GUI)
  find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
  set(CMAKE_AUTOMOC ON)
  set(CMAKE_AUTORCC ON)

  include(FetchContent)
  FetchContent_Declare(qrcodegen
    GIT_REPOSITORY https://github.com/nayuki/QR-Code-generator.git
    GIT_TAG v1.8.0)
  FetchContent_MakeAvailable(qrcodegen)

  qt_add_executable(FileServer WIN32
    src/gui/main.cpp
    src/gui/MainWindow.cpp
    src/gui/MainWindow.h
    src/gui/ServerController.cpp
    src/gui/ServerController.h
    ${qrcodegen_SOURCE_DIR}/cpp/qrcodegen.cpp
    resources/resources.qrc)
  if(WIN32)
    target_sources(FileServer PRIVATE resources/app.rc)
  endif()
  target_include_directories(FileServer PRIVATE ${qrcodegen_SOURCE_DIR}/cpp)
  target_compile_definitions(FileServer PRIVATE APP_VERSION="${APP_VERSION}")
  target_link_libraries(FileServer PRIVATE fscore Qt6::Widgets Qt6::Network)
endif()
