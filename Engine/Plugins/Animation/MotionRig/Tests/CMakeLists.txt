cmake_minimum_required(VERSION 3.20)
project(MotionRigHeadlessTests LANGUAGES CXX)
# Runs the actual plugin and graph evaluator without the graphical editor dependencies.
get_filename_component(AE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(MOTIONRIG_SANITIZERS "Enable address and undefined-behavior sanitizers" ON)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "This headless harness currently targets Linux. Use AETests on other platforms.")
endif()
if(NOT EXISTS "${AE_ROOT}/ThirdParty/googletest/CMakeLists.txt")
    message(FATAL_ERROR "Populate the repository ThirdParty dependencies with AEBT first.")
endif()
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_subdirectory("${AE_ROOT}/ThirdParty/googletest" "googletest" EXCLUDE_FROM_ALL)
add_compile_options(-ffunction-sections -fdata-sections)
add_link_options(-Wl,--gc-sections)
if(MOTIONRIG_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
set(MOTIONRIG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_library(MotionRigLibrary SHARED
    "${MOTIONRIG_ROOT}/Runtime/Internal/motionrig.cpp"
    "${MOTIONRIG_ROOT}/Library/Internal/motionrig_plugin.cpp")
target_include_directories(MotionRigLibrary PRIVATE
    "${AE_ROOT}/Engine/PluginSDK/Expose" "${MOTIONRIG_ROOT}/Runtime/Expose")

set(AE_SOURCES
    Engine/Runtime/PluginRuntime/Internal/plugin_graph_service.cpp
    Engine/Runtime/Objects/Animation/Internal/animation_external_node.cpp
    Engine/Runtime/Component/Internal/animation_graph_component.cpp
    Engine/PluginSDK/Internal/plugin_host_context.cpp
    Engine/PluginSDK/Internal/plugin_service_registry.cpp
    Engine/PluginSDK/Internal/native_plugin_host.cpp
    Engine/PluginSDK/Internal/plugin_registry.cpp
    Engine/PluginSDK/Internal/plugin_manifest_validation.cpp
    Engine/Runtime/Objects/Animation/Internal/animation_graph.cpp
    Engine/Runtime/Core/Math/Internal/quaternion.cpp
    Engine/Runtime/Core/Math/Internal/vector3.cpp
    Engine/Runtime/Objects/Animation/Internal/skeleton_3d.cpp
    Engine/Runtime/Objects/Animation/Internal/animation_sequencer.cpp
    Engine/Runtime/Objects/Animation/Internal/two_bone_ik_3d.cpp
    Engine/Runtime/Objects/Animation/Internal/state_machine_alias.cpp
    Engine/Runtime/Objects/Animation/Internal/state_machine_conduit.cpp
    Engine/Runtime/Objects/Animation/Internal/state_machine_events.cpp
    Engine/Runtime/Objects/Animation/Internal/state_machine_transition_rule.cpp
    Engine/Runtime/Objects/3D/Internal/object_3d_common.cpp
    Engine/Runtime/Retarget/Runtime/Internal/retarget_playback.cpp
    Engine/Runtime/Retarget/Runtime/Internal/retarget_humanoid.cpp
    Engine/Runtime/Retarget/Runtime/Internal/retarget_names.cpp
    Engine/Runtime/Retarget/Runtime/Internal/retarget_skeleton.cpp
    Engine/Runtime/Objects/3D/Tests/animation_external_node_tests.cpp
    Engine/Runtime/PluginRuntime/Tests/plugin_graph_pose_service_tests.cpp
    Engine/Runtime/PluginRuntime/Tests/motionrig_plugin_tests.cpp)
list(TRANSFORM AE_SOURCES PREPEND "${AE_ROOT}/")
add_executable(MotionRigTests ${AE_SOURCES} motionrig_tests.cpp "${MOTIONRIG_ROOT}/Runtime/Internal/motionrig.cpp")
# Engine modules expose headers from named Expose/Internal directories; no editor sources are linked.
file(GLOB_RECURSE AE_DIRECTORIES LIST_DIRECTORIES true "${AE_ROOT}/Engine/*")
foreach(DIRECTORY IN LISTS AE_DIRECTORIES)
    if(IS_DIRECTORY "${DIRECTORY}" AND DIRECTORY MATCHES "/(Expose|Internal)$")
        target_include_directories(MotionRigTests PRIVATE "${DIRECTORY}")
    endif()
endforeach()
target_include_directories(MotionRigTests PRIVATE "${AE_ROOT}/ThirdParty/fmt/include"
    "${AE_ROOT}/ThirdParty/nlohmann_json/single_include" "${CMAKE_CURRENT_BINARY_DIR}")
set(REFERENCE_JSON "${AE_ROOT}/Engine/Runtime/Retarget/Runtime/Data/humanoid_reference.json")
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/humanoid_reference_json.inc"
    COMMAND Python3::Interpreter "${AE_ROOT}/Engine/Tools/embed_file.py" "${REFERENCE_JSON}"
            "${CMAKE_CURRENT_BINARY_DIR}/humanoid_reference_json.inc" ae_retarget_humanoid_json
    DEPENDS "${REFERENCE_JSON}" "${AE_ROOT}/Engine/Tools/embed_file.py" VERBATIM)
target_sources(MotionRigTests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/humanoid_reference_json.inc")
target_compile_definitions(MotionRigTests PRIVATE AE_BUILD_CONFIGURATION_RELEASE=1 AE_SHIPPING=0
    AE_PROFILE_ASSERTIONS_ENABLED=0 AE_PROFILE_DEFAULT_LOG_LEVEL=2 AE_COMPILED_LOG_LEVEL=0 AE_HAS_STD_FORMAT=0
    AE_MOTIONRIG_LIBRARY_PATH="$<TARGET_FILE:MotionRigLibrary>")
target_link_libraries(MotionRigTests PRIVATE GTest::gtest_main Threads::Threads ${CMAKE_DL_LIBS})
add_dependencies(MotionRigTests MotionRigLibrary)
enable_testing()
add_test(NAME MotionRigHeadless COMMAND MotionRigTests)

add_executable(MotionRigBenchmark "${MOTIONRIG_ROOT}/Benchmarks/motionrig_benchmark.cpp"
    "${MOTIONRIG_ROOT}/Runtime/Internal/motionrig.cpp")
target_include_directories(MotionRigBenchmark PRIVATE "${AE_ROOT}/Engine/PluginSDK/Expose" "${MOTIONRIG_ROOT}/Runtime/Expose")
