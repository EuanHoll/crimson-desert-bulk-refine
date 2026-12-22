cmake_minimum_required(VERSION 3.24)
project(CrimsonDesertBulkRefine VERSION 1.1.0 LANGUAGES C CXX RC)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Crimson Desert Bulk Refine requires Windows x64.")
endif()

option(BULK_REFINE_XBOX_DEBUG "Build the experimental Xbox PC / Microsoft Store 1.0.0.4015 plugin" OFF)
add_library(game_inventory STATIC src/game_inventory.cpp)
if(BULK_REFINE_XBOX_DEBUG)
    target_compile_definitions(game_inventory PUBLIC BULK_REFINE_XBOX_DEBUG)
endif()
target_compile_features(game_inventory PUBLIC cxx_std_20)
target_include_directories(game_inventory PUBLIC src)
target_link_libraries(game_inventory PRIVATE psapi version)

add_library(refinement_plan STATIC src/refinement_plan.cpp)
target_compile_features(refinement_plan PUBLIC cxx_std_20)
target_include_directories(refinement_plan PUBLIC src)

add_library(material_plan STATIC src/material_plan.cpp src/recipe_table.cpp)
target_link_libraries(material_plan PUBLIC game_inventory refinement_plan)

include(FetchContent)
FetchContent_Declare(minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.4
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(minhook)

set(BUILD_SHARED_LIBS OFF)
FetchContent_Declare(hidapi
    GIT_REPOSITORY https://github.com/libusb/hidapi.git
    GIT_TAG hidapi-0.16.0
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(hidapi)

add_library(playstation_input STATIC src/playstation_input.cpp)
target_compile_features(playstation_input PUBLIC cxx_std_20)
target_include_directories(playstation_input PUBLIC src)
target_link_libraries(playstation_input PRIVATE hidapi::hidapi)

add_library(BulkRefine MODULE src/plugin.cpp src/smithy.cpp src/smithy_offer.cpp src/exchange_request.cpp src/overlay.cpp src/plugin.rc)
set_source_files_properties(src/plugin.rc PROPERTIES COMPILE_DEFINITIONS
    "BULK_REFINE_VERSION=\"${PROJECT_VERSION}\";BULK_REFINE_VERSION_NUMBERS=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0")
target_link_libraries(BulkRefine PRIVATE game_inventory refinement_plan material_plan playstation_input minhook user32 gdi32 xinput)
set_target_properties(BulkRefine PROPERTIES PREFIX "" SUFFIX ".asi")

include(CTest)
if(BUILD_TESTING)
    add_executable(inventory_probe tests/inventory_probe.cpp)
    target_link_libraries(inventory_probe PRIVATE material_plan)
    add_test(NAME rejects_unrelated_process COMMAND inventory_probe)
    add_test(NAME loads_asi COMMAND inventory_probe --module $<TARGET_FILE:BulkRefine>)

    # Match the game's name and version resource, but none of its code.
    foreach(revision IN ITEMS 4014 4015 4090)
        add_executable(version_test_${revision} tests/version_test.cpp tests/version_test.rc)
        target_compile_definitions(version_test_${revision} PRIVATE TEST_REVISION=${revision})
        target_link_libraries(version_test_${revision} PRIVATE game_inventory)
        set_target_properties(version_test_${revision} PROPERTIES OUTPUT_NAME CrimsonDesert
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixtures/${revision}")
        add_test(NAME version_${revision} COMMAND version_test_${revision})
    endforeach()

    add_executable(refinement_plan_test tests/refinement_plan_test.cpp)
    target_link_libraries(refinement_plan_test PRIVATE refinement_plan)
    add_test(NAME refinement_plan COMMAND refinement_plan_test)

    add_executable(material_plan_test tests/material_plan_test.cpp)
    target_link_libraries(material_plan_test PRIVATE material_plan)
    add_test(NAME material_plan COMMAND material_plan_test)

    add_executable(smithy_offer_test tests/smithy_offer_test.cpp src/smithy_offer.cpp)
    target_link_libraries(smithy_offer_test PRIVATE game_inventory refinement_plan)
    add_test(NAME smithy_offer COMMAND smithy_offer_test)

    add_executable(playstation_input_test tests/playstation_input_test.cpp)
    target_link_libraries(playstation_input_test PRIVATE playstation_input)
    add_test(NAME playstation_input COMMAND playstation_input_test)

    add_executable(smithy_flow_test tests/smithy_flow_test.cpp src/smithy_offer.cpp src/exchange_request.cpp src/overlay.cpp)
    target_link_libraries(smithy_flow_test PRIVATE game_inventory refinement_plan material_plan playstation_input minhook user32 gdi32 xinput)
    add_test(NAME smithy_preview_and_cancel COMMAND smithy_flow_test)
endif()

if(MSVC)
    target_compile_options(game_inventory PRIVATE /W4 /permissive-)
    target_compile_options(refinement_plan PRIVATE /W4 /permissive-)
    target_compile_options(material_plan PRIVATE /W4 /permissive-)
    target_compile_options(playstation_input PRIVATE /W4 /permissive-)
    target_compile_options(BulkRefine PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")
    if(BUILD_TESTING)
        target_compile_options(smithy_flow_test PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")
    endif()
endif()
