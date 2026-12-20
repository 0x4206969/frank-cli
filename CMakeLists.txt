cmake_minimum_required(VERSION 3.25)
option(BUILD_TESTING "Build the offline tests" ON)
if(BUILD_TESTING)
  list(APPEND VCPKG_MANIFEST_FEATURES tests)
endif()
project(fhwin VERSION 0.4.0 LANGUAGES CXX)
if(NOT WIN32 OR NOT MSVC)
  message(FATAL_ERROR "fhwin requires Windows and the MSVC toolchain")
endif()
find_package(nlohmann_json CONFIG REQUIRED)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
add_compile_options(/utf-8 /permissive- /W4 /EHsc /Zc:__cplusplus /bigobj)

add_library(fhcore STATIC
    src/cli/auth.cpp
    src/cli/history.cpp
    src/cli/browser.cpp
    src/cli/identity.cpp
    src/cli/secret.cpp
    src/cli/settings.cpp
    src/cli/terminal.cpp
    src/cli/timings.cpp
    src/cli/console.cpp
    src/cli/context_view.cpp
    src/core/agent_loop.cpp
    src/core/context.cpp
    src/core/meter.cpp
    src/core/timeline.cpp
    src/core/session_store.cpp
    src/providers/responses.cpp
    src/providers/wire.cpp
    src/win32/files.cpp
    src/win32/http.cpp
    src/win32/shell.cpp)
target_include_directories(fhcore PUBLIC src)
target_link_libraries(fhcore PUBLIC nlohmann_json::nlohmann_json PRIVATE
    advapi32 bcrypt crypt32 ole32 shell32 winhttp ws2_32)
target_precompile_headers(fhcore PRIVATE <nlohmann/json.hpp>)

add_executable(fhwin src/cli/main.cpp)
target_link_libraries(fhwin PRIVATE fhcore)
target_compile_definitions(fhwin PRIVATE FHWIN_VERSION="${PROJECT_VERSION}")

include(CTest)
if(BUILD_TESTING)
  find_package(Catch2 3 CONFIG REQUIRED)
  add_executable(shell_helper tests/shell_helper.cpp)
  add_executable(ctrl_break tests/ctrl_break.cpp)
  add_executable(login_console tests/login_console.cpp)
  target_link_libraries(login_console PRIVATE user32)
  add_test(NAME terminal_login COMMAND login_console "$<TARGET_FILE:fhwin>")
  set_tests_properties(terminal_login PROPERTIES TIMEOUT 60)
  add_executable(fh_tests tests/agent_test.cpp tests/session_test.cpp
      tests/auth_test.cpp tests/identity_test.cpp tests/browser_test.cpp tests/secret_test.cpp
      tests/shell_test.cpp tests/provider_test.cpp tests/terminal_test.cpp)
  target_link_libraries(fh_tests PRIVATE fhcore Catch2::Catch2WithMain ws2_32)
  add_dependencies(fh_tests shell_helper)
  include(Catch)
  catch_discover_tests(fh_tests PROPERTIES TIMEOUT 60)
  find_program(NODE_EXE node REQUIRED)
  add_test(NAME cli_end_to_end COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e.mjs"
      "$<TARGET_FILE:fhwin>" "$<TARGET_FILE:ctrl_break>" "$<TARGET_FILE:login_console>")
  add_test(NAME paper_protocol COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/paper.mjs" "$<TARGET_FILE:fhwin>")
  set_tests_properties(paper_protocol PROPERTIES TIMEOUT 90)
  set_tests_properties(cli_end_to_end PROPERTIES TIMEOUT 120)
endif()

install(TARGETS fhwin RUNTIME DESTINATION .)
install(FILES README.md DESTINATION .)
install(DIRECTORY research DESTINATION . FILES_MATCHING PATTERN "*.py" PATTERN "*.md" PATTERN "requirements.txt" PATTERN "__pycache__" EXCLUDE)
install(FILES "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/nlohmann-json/copyright"
    DESTINATION . RENAME nlohmann-json-LICENSE.txt)
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "fhwin-${PROJECT_VERSION}-windows-x64")
include(CPack)
