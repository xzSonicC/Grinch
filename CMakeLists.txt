# GRINCH — C++ utility client for Minecraft 1.21.11 (single-player, Fabric).
# Targets:
#   grinch_core      shared logic: modules/settings/client/configs (no JNI)
#   imgui          vendored Dear ImGui 1.91.6 (+ GL3 + Win32 backends)
#   minhook        vendored MinHook 1.3.3
#   grinch_internal  the in-process DLL (JNI + hooks + menu) -- manual-mapped by the loader
cmake_minimum_required(VERSION 3.24)
if(CMAKE_BUILD_TYPE AND NOT DEFINED CMAKE_TRY_COMPILE_CONFIGURATION)
  set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
endif()
project(GRINCH LANGUAGES C CXX)

option(GRINCH_BUILD_FABRIC "Build the Fabric 1.21.11 startup mod" OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded") # static CRT: no VC redist dependency in javaw

if (MSVC)
  add_compile_options(/W3 /MP /permissive- /Zc:preprocessor)
  add_definitions(-DUNICODE -D_UNICODE -D_CRT_SECURE_NO_WARNINGS)
endif()
if (MSVC AND NOT GRINCH_BUILD_FABRIC)
  # /Zc:threadSafeInit-: function-local statics use a plain guard dword
  # instead of the UCRT epoch protocol. The epoch lives at TLS+4 of the image's
  # TLS block, and in the target process a foreign library keeps a stale cached
  # TLS index and overwrites our slot with a ZEROED block on every thread --
  # epoch 0 makes every fresh guard fast-path past its constructor (NULL-bucket
  # crash during static init). We cannot win that slot; we remove the need for
  # it. Our init is single-threaded (initterm -> boot -> workers), so the
  # non-thread-safe guard is correct.
  add_compile_options(/Zc:threadSafeInit-)
endif()

# ---------------------------------------------------------------- grinch_core
add_library(grinch_core STATIC
  core/module.cpp
  core/module_defs.cpp
  core/module_defs_port.cpp
  core/module_defs_activity.cpp
  core/client.cpp
  modules/helpers.cpp
  modules/managers.cpp
  modules/combat.cpp
  modules/movement.cpp
  modules/utility.cpp
  modules/visual.cpp
  modules/options.cpp
  modules/port_anchor.cpp
  modules/port_mace.cpp
  modules/port_combat.cpp
  modules/port_utility.cpp
  modules/port_visual.cpp
  modules/heart_math.cpp
  modules/overlays.cpp)
target_sources(grinch_core PRIVATE modules/activity_analysis.cpp modules/activity_modules.cpp)
target_include_directories(grinch_core PUBLIC ${CMAKE_SOURCE_DIR})
target_include_directories(grinch_core PUBLIC vendor) # nlohmann/json.hpp
if (GRINCH_BUILD_FABRIC)
  target_compile_definitions(grinch_core PRIVATE GRINCH_FABRIC_STARTUP)
endif()

include(CTest)
if (BUILD_TESTING)
  add_executable(grinch_activity_tests tests/activity_tests.cpp modules/activity_analysis.cpp)
  target_include_directories(grinch_activity_tests PRIVATE ${CMAKE_SOURCE_DIR})
  add_test(NAME activity_modules COMMAND grinch_activity_tests)
  add_executable(grinch_activity_ui_tests tests/activity_ui_tests.cpp)
  target_link_libraries(grinch_activity_ui_tests PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,grinch_core>")
  add_dependencies(grinch_activity_tests grinch_activity_ui_tests)
  add_test(NAME activity_ui_config COMMAND grinch_activity_ui_tests)
  add_test(NAME player_bypass_display COMMAND grinch_activity_ui_tests --player-bypass)
  add_test(NAME block_esp_scan COMMAND grinch_activity_ui_tests --block-esp)
  set_tests_properties(activity_ui_config PROPERTIES
    ENVIRONMENT "LOCALAPPDATA=${CMAKE_CURRENT_BINARY_DIR}/activity-test-profile")
endif()

# ---------------------------------------------------------------- imgui
add_library(imgui STATIC
  vendor/imgui/imgui.cpp
  vendor/imgui/imgui_draw.cpp
  vendor/imgui/imgui_tables.cpp
  vendor/imgui/imgui_widgets.cpp
  vendor/imgui/misc/cpp/imgui_stdlib.cpp
  vendor/imgui/backends/imgui_impl_opengl3.cpp
  vendor/imgui/backends/imgui_impl_win32.cpp)
if (NOT GRINCH_BUILD_FABRIC)
  target_sources(imgui PRIVATE vendor/imgui/backends/imgui_impl_dx11.cpp)
endif()
target_include_directories(imgui PUBLIC vendor/imgui vendor/imgui/backends)

# ---------------------------------------------------------------- grinch_theme
# The shared ImGui look (dark glass + purple accent), used by the menu AND the
# loader. Separate lib so the loader doesn't have to link the whole client.
add_library(grinch_theme STATIC core/theme.cpp)
target_include_directories(grinch_theme PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(grinch_theme PUBLIC imgui)

# ---------------------------------------------------------------- minhook
if (NOT GRINCH_BUILD_FABRIC)
  add_library(minhook STATIC
    vendor/minhook/src/buffer.c
    vendor/minhook/src/hook.c
    vendor/minhook/src/trampoline.c
    vendor/minhook/src/hde/hde32.c
    vendor/minhook/src/hde/hde64.c)
  target_include_directories(minhook PUBLIC vendor/minhook/include)
endif()

# ---------------------------------------------------------------- grinch_internal (DLL)
find_program(GRINCH_ACTIVITY_JAVAC NAMES javac
  HINTS "$ENV{JAVA_HOME}/bin")
if (NOT GRINCH_ACTIVITY_JAVAC)
  message(FATAL_ERROR "The internal activity observer requires a Java 21 javac; set JAVA_HOME")
endif()
get_filename_component(ACTIVITY_JAVA_BIN "${GRINCH_ACTIVITY_JAVAC}" DIRECTORY)
get_filename_component(GRINCH_JDK_DIR "${ACTIVITY_JAVA_BIN}" DIRECTORY)
set(JNI_INCLUDE_DIRS "${GRINCH_JDK_DIR}/include" "${GRINCH_JDK_DIR}/include/win32")
set(ACTIVITY_JAVA "${CMAKE_SOURCE_DIR}/internal/observe/ActivityObserver.java")
set(ACTIVITY_CLASSES "${CMAKE_BINARY_DIR}/activity-observer")
file(MAKE_DIRECTORY "${ACTIVITY_CLASSES}")
execute_process(COMMAND "${GRINCH_ACTIVITY_JAVAC}" --release 21 -proc:none -g:none -encoding UTF-8
  -classpath "${ACTIVITY_CLASSES}" -d "${ACTIVITY_CLASSES}" "${ACTIVITY_JAVA}"
  RESULT_VARIABLE ACTIVITY_JAVA_RESULT ERROR_VARIABLE ACTIVITY_JAVA_ERROR)
if (NOT ACTIVITY_JAVA_RESULT EQUAL 0)
  message(FATAL_ERROR "Activity observer compilation failed: ${ACTIVITY_JAVA_ERROR}")
endif()
file(READ "${ACTIVITY_CLASSES}/grinch/observe/ActivityObserver.class" ACTIVITY_CLASS_HEX HEX)
string(REGEX MATCHALL "([0-9a-f][0-9a-f])" ACTIVITY_CLASS_BYTES "${ACTIVITY_CLASS_HEX}")
list(TRANSFORM ACTIVITY_CLASS_BYTES PREPEND "0x")
list(JOIN ACTIVITY_CLASS_BYTES ", " ACTIVITY_CLASS_ARRAY)
set(ACTIVITY_EMBEDDED "${CMAKE_BINARY_DIR}/embedded_activity_observer.cpp")
file(WRITE "${ACTIVITY_EMBEDDED}"
  "extern \"C\" const unsigned char grinch_activity_observer[] = { ${ACTIVITY_CLASS_ARRAY} };\n"
  "extern \"C\" const unsigned int grinch_activity_observer_size = (unsigned int)sizeof(grinch_activity_observer);\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ACTIVITY_JAVA}")

if (NOT GRINCH_BUILD_FABRIC)
  add_library(grinch_internal SHARED
    core/interop/mcapi.cpp
    core/interop/activity.cpp
    core/interop/activity_observer.cpp
    "${ACTIVITY_EMBEDDED}"
    internal/gl_hook.cpp
    internal/wndproc.cpp
    internal/menu.cpp
    internal/blur.cpp
    internal/dllmain.cpp)
  target_include_directories(grinch_internal PRIVATE ${JNI_INCLUDE_DIRS})
  # Behavior registration objects are referenced by their static initializers.
  target_link_libraries(grinch_internal PRIVATE
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,grinch_core>" grinch_theme imgui minhook opengl32)
  set_target_properties(grinch_internal PROPERTIES
    OUTPUT_NAME "grinch-internal"
    PREFIX "")
endif()

if (BUILD_TESTING)
  set(ACTIVITY_JAVA_RUNNER "${ACTIVITY_JAVA_BIN}/java.exe")
  set(ACTIVITY_TEST_CLASSES "${CMAKE_BINARY_DIR}/activity-observer-tests")
  file(MAKE_DIRECTORY "${ACTIVITY_TEST_CLASSES}")
  file(GLOB_RECURSE ACTIVITY_OBSERVER_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tests/observer/*.java")
  execute_process(COMMAND "${GRINCH_ACTIVITY_JAVAC}" --release 21 -proc:none -g:none -encoding UTF-8
    -classpath "${ACTIVITY_CLASSES}" -d "${ACTIVITY_TEST_CLASSES}" ${ACTIVITY_OBSERVER_TEST_SOURCES}
    RESULT_VARIABLE ACTIVITY_TEST_JAVA_RESULT ERROR_VARIABLE ACTIVITY_TEST_JAVA_ERROR)
  if (NOT ACTIVITY_TEST_JAVA_RESULT EQUAL 0)
    message(FATAL_ERROR "Activity observer fixture compilation failed: ${ACTIVITY_TEST_JAVA_ERROR}")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ACTIVITY_OBSERVER_TEST_SOURCES})
  add_library(grinch_activity_observer_fixture SHARED core/interop/activity_observer.cpp tests/activity_observer_fixture.cpp)
  target_compile_definitions(grinch_activity_observer_fixture PRIVATE GRINCH_ACTIVITY_OBSERVER_FIXTURE)
  target_include_directories(grinch_activity_observer_fixture PRIVATE ${CMAKE_SOURCE_DIR} ${JNI_INCLUDE_DIRS})
  add_dependencies(grinch_activity_tests grinch_activity_observer_fixture)
  add_test(NAME activity_observer_jni COMMAND "${ACTIVITY_JAVA_RUNNER}" -Xcheck:jni
    -cp "${ACTIVITY_TEST_CLASSES};${ACTIVITY_CLASSES}" ActivityObserverTest "$<TARGET_FILE:grinch_activity_observer_fixture>")
endif()

if (GRINCH_BUILD_FABRIC)
  add_subdirectory(fabric)
  return()
endif()

# Compile the external client agent before embedding the resulting JAR.
set(AGENT_SOURCE_DIR "${CMAKE_SOURCE_DIR}/agent/src/grinch/agent")
set(AGENT_SOURCES
  "${AGENT_SOURCE_DIR}/Agent.java"
  "${AGENT_SOURCE_DIR}/Attach.java"
  "${AGENT_SOURCE_DIR}/Hooks.java"
  "${AGENT_SOURCE_DIR}/Names.java"
  "${AGENT_SOURCE_DIR}/TickHook.java")
set(AGENT_CLASSES "${CMAKE_BINARY_DIR}/agent-classes")
set(AGENT_MANIFEST "${CMAKE_BINARY_DIR}/agent-manifest.mf")
set(AGENT_JAR "${CMAKE_BINARY_DIR}/grinch-agent.jar")
file(MAKE_DIRECTORY "${AGENT_CLASSES}")
file(WRITE "${AGENT_MANIFEST}" "Manifest-Version: 1.0\nAgent-Class: grinch.agent.Agent\nCan-Retransform-Classes: true\n\n")
execute_process(COMMAND "${GRINCH_ACTIVITY_JAVAC}" -source 21 -target 21 -encoding UTF-8
  --add-exports java.base/jdk.internal.org.objectweb.asm=ALL-UNNAMED
  -d "${AGENT_CLASSES}" ${AGENT_SOURCES}
  RESULT_VARIABLE AGENT_COMPILE_RESULT ERROR_VARIABLE AGENT_COMPILE_ERROR)
if (NOT AGENT_COMPILE_RESULT EQUAL 0)
  message(FATAL_ERROR "External Java agent compilation failed: ${AGENT_COMPILE_ERROR}")
endif()
execute_process(COMMAND "${ACTIVITY_JAVA_BIN}/jar.exe" --create --file "${AGENT_JAR}"
  --manifest "${AGENT_MANIFEST}" -C "${AGENT_CLASSES}" grinch
  RESULT_VARIABLE AGENT_JAR_RESULT ERROR_VARIABLE AGENT_JAR_ERROR)
if (NOT AGENT_JAR_RESULT EQUAL 0)
  message(FATAL_ERROR "External Java agent packaging failed: ${AGENT_JAR_ERROR}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${AGENT_SOURCES})
file(READ "${AGENT_JAR}" AGENT_HEX HEX)
string(REGEX MATCHALL "([0-9a-f][0-9a-f])" AGENT_BYTES "${AGENT_HEX}")
list(TRANSFORM AGENT_BYTES PREPEND "0x")
list(JOIN AGENT_BYTES ", " AGENT_ARRAY)
set(EMBEDDED_AGENT_SRC "${CMAKE_BINARY_DIR}/embedded_agent.cpp")
file(WRITE "${EMBEDDED_AGENT_SRC}"
  "// Generated from the Grinch Java agent.\n"
  "extern \"C\" const unsigned char grinch_agent_jar[] = { ${AGENT_ARRAY} };\n"
  "extern \"C\" const unsigned int grinch_agent_jar_size = (unsigned int)sizeof(grinch_agent_jar);\n")

add_executable(grinch_external WIN32
  desktop/main.cpp
  desktop/window.cpp
  desktop/dx11.cpp
  desktop/input.cpp
  desktop/attach.cpp
  internal/menu.cpp
  core/external/ExternalGame.cpp
  "${EMBEDDED_AGENT_SRC}")
# WHOLE_ARCHIVE for the same reason as the DLL: behavior registrations are
# static initializers in otherwise-unreferenced objects.
target_link_libraries(grinch_external PRIVATE
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,grinch_core>" grinch_theme imgui
  d3d11 dxgi ws2_32 shell32)
set_target_properties(grinch_external PROPERTIES OUTPUT_NAME "grinch-external")

# ---------------------------------------------------------------- grinch_loader
# Bundle the internal DLL and standalone external executable in Grinch.exe.
enable_language(RC)
set(PAYLOAD_DLL "${CMAKE_BINARY_DIR}/grinch-internal.dll")
set(PAYLOAD_EXTERNAL "${CMAKE_BINARY_DIR}/grinch-external.exe")
set(PAYLOADS_RC "${CMAKE_BINARY_DIR}/payloads.rc")
file(WRITE "${PAYLOADS_RC}"
  "// generated by CMake -- do not edit\r\n"
  "#include <windows.h>\r\n"
  "1 RCDATA \"${PAYLOAD_DLL}\"\r\n"
  "2 RCDATA \"${PAYLOAD_EXTERNAL}\"\r\n")
set_source_files_properties("${PAYLOADS_RC}" PROPERTIES
  OBJECT_DEPENDS "${PAYLOAD_DLL};${PAYLOAD_EXTERNAL}")

add_executable(grinch_loader WIN32
  loader/main.cpp
  loader/ui.cpp
  loader/inject.cpp
  loader/payload.cpp
  desktop/window.cpp
  desktop/dx11.cpp
  "${PAYLOADS_RC}")
add_dependencies(grinch_loader grinch_internal grinch_external)
target_include_directories(grinch_loader PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(grinch_loader PRIVATE grinch_theme imgui d3d11 dxgi)
set_target_properties(grinch_loader PROPERTIES OUTPUT_NAME "Grinch")
