cmake_minimum_required(VERSION 3.21)
project(docuvault LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Concurrent Gui Network Qml Quick QuickControls2 DBus Test)
find_package(SQLite3 REQUIRED)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB docuvault_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM docuvault_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(docuvault_core STATIC ${docuvault_sources})
target_include_directories(docuvault_core PUBLIC src)
target_link_libraries(docuvault_core PUBLIC
  Qt6::Core Qt6::Concurrent Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus SQLite3::SQLite3)
target_compile_options(docuvault_core PUBLIC -Wall -Wextra)

add_executable(docuvault src/main.cpp src/resources.qrc)
target_link_libraries(docuvault PRIVATE docuvault_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(docuvault_tests tests/docuvault_tests.cpp src/resources.qrc)
target_link_libraries(docuvault_tests PRIVATE docuvault_core Qt6::Test)
add_test(NAME docuvault_tests COMMAND docuvault_tests)
set_tests_properties(docuvault_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS docuvault RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/docuvault.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/docuvault.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/docuvault)
