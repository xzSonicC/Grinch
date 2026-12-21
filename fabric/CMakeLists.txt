if (NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
    OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
  message(FATAL_ERROR "The Grinch Fabric package targets Windows x64.")
endif()

file(TO_CMAKE_PATH "$ENV{APPDATA}/.minecraft/libraries" GRINCH_DEFAULT_MC_LIBRARIES)
set(GRINCH_FABRIC_LIBRARIES "${GRINCH_DEFAULT_MC_LIBRARIES}" CACHE PATH
  "Minecraft Launcher library directory for a Fabric 1.21.11 profile")
set(GRINCH_FABRIC_LOADER_JAR
  "${GRINCH_FABRIC_LIBRARIES}/net/fabricmc/fabric-loader/0.19.2/fabric-loader-0.19.2.jar"
  CACHE FILEPATH "Fabric Loader JAR used to compile the Grinch entry point")
set(GRINCH_FABRIC_MIXIN_JAR
  "${GRINCH_FABRIC_LIBRARIES}/net/fabricmc/sponge-mixin/0.17.2+mixin.0.8.7/sponge-mixin-0.17.2+mixin.0.8.7.jar"
  CACHE FILEPATH "Sponge Mixin JAR used to compile the Grinch render callbacks")
foreach(dependency IN ITEMS GRINCH_FABRIC_LOADER_JAR GRINCH_FABRIC_MIXIN_JAR)
  if (NOT EXISTS "${${dependency}}")
    message(FATAL_ERROR "Set ${dependency} to the installed JAR. File missing: ${${dependency}}")
  endif()
endforeach()

add_library(grinch_fabric_native SHARED
  native_startup.cpp
  ${CMAKE_SOURCE_DIR}/core/interop/mcapi.cpp
  ${CMAKE_SOURCE_DIR}/core/interop/activity.cpp
  ${CMAKE_SOURCE_DIR}/core/interop/activity_observer.cpp
  ${CMAKE_SOURCE_DIR}/internal/gl_hook.cpp
  ${CMAKE_SOURCE_DIR}/internal/wndproc.cpp
  ${CMAKE_SOURCE_DIR}/internal/menu.cpp
  ${CMAKE_SOURCE_DIR}/internal/blur.cpp)
target_compile_definitions(grinch_fabric_native PRIVATE GRINCH_FABRIC_STARTUP)
target_include_directories(grinch_fabric_native PRIVATE ${JNI_INCLUDE_DIRS})
target_link_libraries(grinch_fabric_native PRIVATE
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,grinch_core>" grinch_theme imgui opengl32)
set_target_properties(grinch_fabric_native PROPERTIES OUTPUT_NAME "grinch-fabric-native" PREFIX "")

set(GRINCH_FABRIC_PACKAGE "${CMAKE_BINARY_DIR}/grinch-fabric-1.21.11.jar")
set(GRINCH_FABRIC_CLASSES "${CMAKE_CURRENT_BINARY_DIR}/classes")
set(GRINCH_FABRIC_RESOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/resources")
set(GRINCH_FABRIC_STAGING "${CMAKE_CURRENT_BINARY_DIR}/staging")
set(GRINCH_FABRIC_NATIVE_RESOURCE "native/windows-x86_64/grinch-fabric-native.dll")
set(GRINCH_FABRIC_JAVA
  "${CMAKE_CURRENT_SOURCE_DIR}/java/grinch/fabric/GrinchClient.java"
  "${CMAKE_CURRENT_SOURCE_DIR}/java/grinch/fabric/mixin/CameraMixin.java"
  "${CMAKE_CURRENT_SOURCE_DIR}/java/grinch/fabric/mixin/EntityMixin.java"
  "${CMAKE_CURRENT_SOURCE_DIR}/java/grinch/fabric/mixin/RenderSystemMixin.java"
  "${CMAKE_CURRENT_SOURCE_DIR}/java/grinch/fabric/mixin/MinecraftClientMixin.java"
  "${ACTIVITY_JAVA}")

add_custom_command(
  OUTPUT "${GRINCH_FABRIC_PACKAGE}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${GRINCH_FABRIC_CLASSES}"
    "${GRINCH_FABRIC_STAGING}/native/windows-x86_64"
  COMMAND "${GRINCH_ACTIVITY_JAVAC}" --release 21 -proc:none -encoding UTF-8
    -classpath "${GRINCH_FABRIC_LOADER_JAR};${GRINCH_FABRIC_MIXIN_JAR}"
    -d "${GRINCH_FABRIC_CLASSES}" ${GRINCH_FABRIC_JAVA}
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:grinch_fabric_native>"
    "${GRINCH_FABRIC_STAGING}/${GRINCH_FABRIC_NATIVE_RESOURCE}"
  COMMAND "${ACTIVITY_JAVA_BIN}/jar.exe" --create --file "${GRINCH_FABRIC_PACKAGE}"
    -C "${GRINCH_FABRIC_CLASSES}" grinch
    -C "${GRINCH_FABRIC_RESOURCE_DIR}" fabric.mod.json
    -C "${GRINCH_FABRIC_RESOURCE_DIR}" grinch.fabric.mixins.json
    -C "${GRINCH_FABRIC_STAGING}" "${GRINCH_FABRIC_NATIVE_RESOURCE}"
  DEPENDS grinch_fabric_native ${GRINCH_FABRIC_JAVA}
    "${GRINCH_FABRIC_LOADER_JAR}" "${GRINCH_FABRIC_MIXIN_JAR}"
    "${GRINCH_FABRIC_RESOURCE_DIR}/fabric.mod.json"
    "${GRINCH_FABRIC_RESOURCE_DIR}/grinch.fabric.mixins.json"
  COMMENT "Packaging Grinch for Minecraft Fabric 1.21.11"
  VERBATIM)
add_custom_target(grinch_fabric ALL DEPENDS "${GRINCH_FABRIC_PACKAGE}")
