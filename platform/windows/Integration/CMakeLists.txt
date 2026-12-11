cmake_minimum_required(VERSION 3.20)
project(RivetWindowsIntegration LANGUAGES CXX)

if(NOT DEFINED RIVET_ROOT)
  message(FATAL_ERROR "RIVET_ROOT is required")
endif()
if(NOT DEFINED RIVET_RACKET_INCLUDE)
  message(FATAL_ERROR "RIVET_RACKET_INCLUDE is required")
endif()
if(NOT DEFINED RIVET_RACKET_IMPORT_LIB)
  message(FATAL_ERROR "RIVET_RACKET_IMPORT_LIB is required")
endif()

add_executable(RivetIntegration
  main.cpp
  ../runtime/backend.cpp
  ../runtime/win32_pipe_transport.cpp
  ${RIVET_ROOT}/runtime/src/embedded_backend.cpp
  ${RIVET_ROOT}/runtime/src/protocol.cpp
  ${RIVET_ROOT}/runtime/src/utf8.cpp
)

target_compile_features(RivetIntegration PRIVATE cxx_std_17)
target_include_directories(RivetIntegration PRIVATE
  ${RIVET_RACKET_INCLUDE}
  ../runtime
  ${RIVET_ROOT}/runtime/include
)
target_link_libraries(RivetIntegration PRIVATE ${RIVET_RACKET_IMPORT_LIB})

add_executable(RivetFileDialogsTest
  file_dialogs_test.cpp
  ../system/system_services.cpp
)
target_compile_features(RivetFileDialogsTest PRIVATE cxx_std_20)
target_include_directories(RivetFileDialogsTest PRIVATE ../system)
target_link_libraries(RivetFileDialogsTest PRIVATE advapi32 comctl32 ole32 shell32 user32 uuid windowsapp)
enable_testing()
add_test(NAME RivetFileDialogsTest COMMAND RivetFileDialogsTest)
set_tests_properties(RivetFileDialogsTest PROPERTIES TIMEOUT 15)

add_executable(RivetGlobalShortcutsTest global_shortcuts_test.cpp ../system/system_services.cpp)
target_compile_features(RivetGlobalShortcutsTest PRIVATE cxx_std_20)
target_include_directories(RivetGlobalShortcutsTest PRIVATE ../system)
target_link_libraries(RivetGlobalShortcutsTest PRIVATE advapi32 comctl32 ole32 shell32 user32 uuid windowsapp)
add_test(NAME RivetGlobalShortcutsTest COMMAND RivetGlobalShortcutsTest)
set_tests_properties(RivetGlobalShortcutsTest PROPERTIES TIMEOUT 15)
