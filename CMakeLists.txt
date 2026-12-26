cmake_minimum_required(VERSION 3.25)
option(BUILD_TESTING "Build the offline tests" ON)
if(BUILD_TESTING)
  list(APPEND VCPKG_MANIFEST_FEATURES tests)
endif()
project(frank VERSION 1.0.0 LANGUAGES CXX)
# CMake project versions are numeric. Keep the optional RC suffix in the manifest.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS vcpkg.json cmake/package-files.txt)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json" FRANK_MANIFEST)
string(JSON FRANK_VERSION GET "${FRANK_MANIFEST}" version-string)
if(NOT FRANK_VERSION MATCHES "^([0-9]+[.][0-9]+[.][0-9]+)(-rc[.][1-9][0-9]*)?$")
  message(FATAL_ERROR "Unsupported Frank version: ${FRANK_VERSION}")
endif()
if(NOT CMAKE_MATCH_1 STREQUAL PROJECT_VERSION)
  message(FATAL_ERROR "Frank and vcpkg versions disagree")
endif()
if(NOT WIN32 OR NOT MSVC)
  message(FATAL_ERROR "frank requires Windows and the MSVC toolchain")
endif()
find_package(nlohmann_json CONFIG REQUIRED)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
add_compile_options(/utf-8 /permissive- /W4 /EHsc /Zc:__cplusplus /bigobj)

# Keep the CLI self-contained. Track the Markdown inputs even on incremental builds.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    src/prompts/prompt.md src/prompts/fixed-control.md)
# The Microsoft FreeHand base prompt is immutable, including in builds without tests.
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/src/prompts/prompt.md" FREEHAND_PROMPT_SHA256)
if(NOT FREEHAND_PROMPT_SHA256 STREQUAL "aea7a9a804c2c1fa32fc42b90b36dd4cc49cc320afddf1f8ea624766e010802c")
  message(FATAL_ERROR "Restore the original Microsoft FreeHand prompt. Do not edit or extend it.")
endif()
file(READ src/prompts/prompt.md FREEHAND_PROMPT)
file(READ src/prompts/fixed-control.md CONTROL_PROMPT)
configure_file(src/core/prompt.cpp.in generated/prompt.cpp @ONLY NEWLINE_STYLE LF)

add_library(fhcore STATIC
    "${CMAKE_CURRENT_BINARY_DIR}/generated/prompt.cpp"
    src/cli/auth.cpp
    src/cli/history.cpp
    src/cli/update.cpp
    src/cli/search.cpp
    src/cli/memory.cpp
    src/cli/workspace_view.cpp
    src/cli/performance.cpp
    src/core/workspace.cpp
    src/cli/browser.cpp
    src/cli/identity.cpp
    src/cli/secret.cpp
    src/cli/settings.cpp
    src/cli/mcp.cpp
    src/cli/acp.cpp
    src/cli/runtime.cpp
    src/cli/terminal.cpp
    src/cli/timings.cpp
    src/cli/console.cpp
    src/cli/viewer.cpp
    src/cli/context_view.cpp
    src/core/agent_loop.cpp
    src/core/context.cpp
    src/core/compaction.cpp
    src/core/meter.cpp
    src/core/pricing.cpp
    src/core/timeline.cpp
    src/core/session_store.cpp
    src/providers/responses.cpp
    src/providers/wire.cpp
    src/win32/files.cpp
    src/win32/http.cpp
    src/win32/shell.cpp)
target_include_directories(fhcore PUBLIC src)
target_link_libraries(fhcore PUBLIC nlohmann_json::nlohmann_json PRIVATE
    user32 winsqlite3 advapi32 bcrypt crypt32 ole32 shell32 winhttp ws2_32)
target_precompile_headers(fhcore PRIVATE <nlohmann/json.hpp>)

add_executable(frank src/cli/main.cpp)
target_link_libraries(frank PRIVATE fhcore)
target_compile_definitions(frank PRIVATE FRANK_VERSION="${FRANK_VERSION}")
target_compile_definitions(fhcore PRIVATE FRANK_VERSION="${FRANK_VERSION}")

include(CTest)
if(BUILD_TESTING)
  find_package(Catch2 3 CONFIG REQUIRED)
  add_executable(shell_helper tests/shell_helper.cpp)
  add_executable(ctrl_break tests/ctrl_break.cpp)
  add_executable(login_console tests/login_console.cpp)
  target_link_libraries(login_console PRIVATE user32)
  add_test(NAME terminal_login COMMAND login_console "$<TARGET_FILE:frank>")
  set_tests_properties(terminal_login PROPERTIES TIMEOUT 60)
  add_executable(fh_tests tests/recovery_test.cpp tests/agent_test.cpp tests/session_test.cpp
      tests/auth_test.cpp tests/identity_test.cpp tests/browser_test.cpp tests/secret_test.cpp
      tests/shell_test.cpp tests/provider_test.cpp tests/terminal_test.cpp)
  target_link_libraries(fh_tests PRIVATE fhcore Catch2::Catch2WithMain ws2_32)
  add_dependencies(fh_tests shell_helper)
  include(Catch)
  catch_discover_tests(fh_tests PROPERTIES TIMEOUT 60)
  find_program(NODE_EXE node REQUIRED)
  add_test(NAME editor_integrations COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integrations.mjs" "$<TARGET_FILE:frank>")
  set_tests_properties(editor_integrations PROPERTIES TIMEOUT 65)
  add_test(NAME cli_end_to_end COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e.mjs"
      "$<TARGET_FILE:frank>" "$<TARGET_FILE:ctrl_break>" "$<TARGET_FILE:login_console>")
  add_test(NAME local_updates COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/updates.ps1" "$<TARGET_FILE:frank>")
  set_tests_properties(local_updates PROPERTIES TIMEOUT 90)
  add_test(NAME parallel_workers COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/workers.mjs" "$<TARGET_FILE:frank>")
  set_tests_properties(parallel_workers PROPERTIES TIMEOUT 65)
  # Let Windows PowerShell discover its own modules, not the parent pwsh modules.
  set_tests_properties(local_updates parallel_workers PROPERTIES ENVIRONMENT_MODIFICATION "PSModulePath=unset:")
  add_test(NAME paper_protocol COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/paper.mjs" "$<TARGET_FILE:frank>")
  set_tests_properties(paper_protocol PROPERTIES TIMEOUT 90)
  add_executable(fh_runtime_probe tests/runtime_probe.cpp)
  target_link_libraries(fh_runtime_probe PRIVATE fhcore)
  add_executable(fh_workspace_probe tests/workspace_probe.cpp)
  target_link_libraries(fh_workspace_probe PRIVATE fhcore)
  add_test(NAME workspace_v2_benchmark COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/workspace-v2.mjs"
      "$<TARGET_FILE:frank>" "$<TARGET_FILE:fh_workspace_probe>")
  set_tests_properties(workspace_v2_benchmark PROPERTIES TIMEOUT 120)
  add_executable(fh_memory_probe tests/memory_probe.cpp)
  target_link_libraries(fh_memory_probe PRIVATE fhcore)
  add_test(NAME memory_benchmark COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/memory.mjs"
      "$<TARGET_FILE:fh_memory_probe>")
  set_tests_properties(memory_benchmark PROPERTIES TIMEOUT 90)
  add_executable(fh_memory_v2_probe tests/memory_v2_probe.cpp)
  target_link_libraries(fh_memory_v2_probe PRIVATE fhcore)
  add_test(NAME memory_v2_benchmark COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/memory-v2.mjs"
      "$<TARGET_FILE:fh_memory_v2_probe>")
  set_tests_properties(memory_v2_benchmark PROPERTIES TIMEOUT 90)
  add_test(NAME coding_task_controls COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/task-checks.mjs")
  add_test(NAME coding_task_replay COMMAND "${NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/compare-runtime.mjs"
      --tasks "$<TARGET_FILE:frank>")
  set_tests_properties(coding_task_controls coding_task_replay PROPERTIES TIMEOUT 120)
  # A nested build must not inherit the invoking agent's project scope.
  set_tests_properties(cli_end_to_end PROPERTIES TIMEOUT 120
      ENVIRONMENT_MODIFICATION "FHWIN_HISTORY_PROJECT=unset:;FHWIN_HISTORY_EXE=unset:;FREEHAND_SESSION=unset:")
endif()

install(TARGETS frank RUNTIME DESTINATION .)
# Package only reviewed paths, including when building from a developer checkout.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/package-files.txt" FRANK_PACKAGE_FILES)
foreach(item IN LISTS FRANK_PACKAGE_FILES)
  get_filename_component(folder "${item}" DIRECTORY)
  if(folder STREQUAL "")
    set(folder ".")
  endif()
  install(FILES "${item}" DESTINATION "${folder}")
endforeach()
install(FILES src/prompts/Microsoft-FreeHand-LICENSE.txt src/prompts/pi-mono-LICENSE.txt DESTINATION .)
install(FILES "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/nlohmann-json/copyright"
    DESTINATION . RENAME nlohmann-json-LICENSE.txt)
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "frank-cli-${FRANK_VERSION}-windows-x64")
include(CPack)
