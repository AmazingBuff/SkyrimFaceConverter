cmake_minimum_required(VERSION 3.25)
project(SkyrimFaceConverter VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Eigen3 3.4 CONFIG REQUIRED)
find_package(CGAL 6 CONFIG REQUIRED)

include(FetchContent)
FetchContent_Declare(
    nifly
    URL https://codeload.github.com/ousnius/nifly/tar.gz/47993ec6540a09453f6d53fded6c1eec91dcf3eb
    URL_HASH SHA256=6bed29204f1d5ec647714a36496fa49203ac9a1aa8c75847f216eb62736f50c0
)
FetchContent_MakeAvailable(nifly)

add_executable(skyrim-face)
target_sources(
    skyrim-face
    PRIVATE
    src/main.cpp
    src/mesh.cpp
    src/nif_mesh.cpp
    src/fit.cpp
    src/surface_map.cpp
    src/tri.cpp
)
target_link_libraries(skyrim-face PRIVATE Eigen3::Eigen CGAL::CGAL nifly)
target_compile_features(skyrim-face PRIVATE cxx_std_23)
set_target_properties(skyrim-face PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(skyrim-face PRIVATE /W4 /utf-8)
endif()

include(CTest)
if(BUILD_TESTING)
    set(SFC_REAL_TEMPLATE_MANIFEST "" CACHE FILEPATH "Local manifest of standard Head Part NIF and TRI assets")
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    add_executable(sfc-create-fixtures tests/create_fixtures.cpp)
    target_link_libraries(sfc-create-fixtures PRIVATE nifly)
    target_compile_features(sfc-create-fixtures PRIVATE cxx_std_23)
    set(sample_arguments)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.cache/downloads/LeePerrySmith.obj" AND
        EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.cache/verification/scan_to_vanilla_landmarks.txt")
        list(APPEND sample_arguments --sample-cache "${CMAKE_CURRENT_SOURCE_DIR}/.cache")
    endif()
    add_test(NAME face-conversion-acceptance
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/acceptance.py"
            "$<TARGET_FILE:skyrim-face>" "$<TARGET_FILE:sfc-create-fixtures>" ${sample_arguments}
    )
    if(SFC_REAL_TEMPLATE_MANIFEST)
        add_test(NAME face-real-template-matrix
            COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/template_matrix.py"
                "$<TARGET_FILE:skyrim-face>" "${SFC_REAL_TEMPLATE_MANIFEST}" --standard-heads
        )
    endif()
endif()
