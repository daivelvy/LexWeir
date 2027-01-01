cmake_minimum_required(VERSION 3.22)

project(lexweir_studio
  VERSION 0.1.0
  DESCRIPTION "LexWeir Studio — Standalone Qt 6 QML Cross-Platform Control Plane Desktop UI (MVP 1.1)"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LEXWEIR_STUDIO_BUILD_TESTS "Build QtTest ViewModel and IPC unit tests" ON)

# LGPLv3 Qt 6 dynamic-linked modules ONLY (strictly zero commercial / GPL-only modules).
# Qt6::Widgets is used solely for native QApplication / QSystemTrayIcon / QMenu support.
find_package(Qt6 6.4 REQUIRED COMPONENTS
  Core
  Gui
  Quick
  QuickControls2
  Network
  Widgets
)

if(LEXWEIR_STUDIO_BUILD_TESTS)
  find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
endif()

add_library(lexweir_studio_core STATIC
  src/studio_types.hpp
  src/studio_types.cpp
  src/control_plane_client.hpp
  src/mock_control_plane_client.hpp
  src/mock_control_plane_client.cpp
  src/uds_control_plane_client.hpp
  src/uds_control_plane_client.cpp
  src/traffic_viewmodel.hpp
  src/traffic_viewmodel.cpp
  src/studio_controller.hpp
  src/studio_controller.cpp
  src/studio_tray_controller.hpp
  src/studio_tray_controller.cpp
)

target_include_directories(lexweir_studio_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  # Read-only header include for pure C++20 ControlPlane IPC DTOs (src/policy/control_plane_protocol.hpp).
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src"
)

target_link_libraries(lexweir_studio_core PUBLIC
  Qt6::Core
  Qt6::Gui
  Qt6::Network
  Qt6::Widgets
)

if(MSVC)
  target_compile_options(lexweir_studio_core PRIVATE /W4 /utf-8)
else()
  target_compile_options(lexweir_studio_core PRIVATE
    -Wall -Wextra -Wpedantic
    -Werror=return-type
    -Wshadow
    -Wnon-virtual-dtor
  )
endif()

set(STUDIO_QML_FILES
  qml/Theme.qml
  qml/Main.qml
  qml/TopBar.qml
  qml/Sidebar.qml
  qml/TrafficPage.qml
  qml/TrafficDrawer.qml
  qml/TrayPulsePopover.qml
  qml/PoolsPage.qml
  qml/UpstreamDrawer.qml
  qml/AgentsPage.qml
  qml/AgentDrawer.qml
  qml/StudioModal.qml
)

foreach(qml_file ${STUDIO_QML_FILES})
  get_filename_component(qml_name "${qml_file}" NAME)
  set_source_files_properties("${qml_file}" PROPERTIES QT_RESOURCE_ALIAS "${qml_name}")
endforeach()
set_source_files_properties(qml/Theme.qml PROPERTIES
  QT_QML_SINGLETON_TYPE TRUE
)

qt_add_library(lexweir_studio_ui STATIC)
qt_add_qml_module(lexweir_studio_ui
  URI LexWeir.Studio
  VERSION 1.0
  RESOURCE_PREFIX "/qt/qml"
  OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/LexWeir/Studio"
  QML_FILES ${STUDIO_QML_FILES}
)
target_link_libraries(lexweir_studio_ui PUBLIC
  Qt6::Core
  Qt6::Gui
  Qt6::Quick
  Qt6::QuickControls2
)

qt_add_executable(lexweir-studio
  src/main.cpp
)

target_link_libraries(lexweir-studio PRIVATE
  lexweir_studio_core
  lexweir_studio_ui
  lexweir_studio_uiplugin
  Qt6::Core
  Qt6::Gui
  Qt6::Quick
  Qt6::QuickControls2
  Qt6::Network
  Qt6::Widgets
)

if(LEXWEIR_STUDIO_BUILD_TESTS)
  enable_testing()

  qt_add_executable(lexweir_studio_viewmodel_test
    tests/studio_viewmodel_test.cpp
    ../../src/policy/agent_router.cpp
    ../../src/policy/policy_loader.cpp
  )

  target_link_libraries(lexweir_studio_viewmodel_test PRIVATE
    lexweir_studio_core
    lexweir_studio_ui
    lexweir_studio_uiplugin
    Qt6::Core
    Qt6::Gui
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Network
    Qt6::Widgets
    Qt6::Test
  )

  add_test(
    NAME lexweir.studio.viewmodel
    COMMAND lexweir_studio_viewmodel_test
  )
  set_tests_properties(lexweir.studio.viewmodel PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
  )
endif()
