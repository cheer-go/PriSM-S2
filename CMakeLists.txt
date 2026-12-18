cmake_minimum_required(VERSION 3.22)
project(prism_s2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(prism_geometry src/geometry.cpp)
target_include_directories(prism_geometry PUBLIC include)
target_compile_options(prism_geometry PRIVATE -Wall -Wextra -Wpedantic)

# The old centralized mocks are an independent regression oracle only.
add_library(prism_s2
    src/mock_crypto.cpp
    src/protocol.cpp
    src/fixtures.cpp
    src/report.cpp)
target_include_directories(prism_s2 PUBLIC include)
target_link_libraries(prism_s2 PUBLIC prism_geometry)
target_compile_options(prism_s2 PRIVATE -Wall -Wextra -Wpedantic)

add_executable(prism_s2_oracle src/main.cpp)
target_link_libraries(prism_s2_oracle PRIVATE prism_s2)

add_executable(prism_s2_variable_experiments src/variable_experiment_main.cpp)
target_link_libraries(prism_s2_variable_experiments PRIVATE prism_s2)
target_compile_options(prism_s2_variable_experiments PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(prism_s2_tests tests/test_prism_s2.cpp)
target_link_libraries(prism_s2_tests PRIVATE prism_s2)
target_compile_options(prism_s2_tests PRIVATE -Wall -Wextra -Wpedantic)
foreach(case_name IN ITEMS
        complete_inside complete_outside high_coverage low_coverage multi_round
        max_depth_rejection threshold_equal custom_rho zero_depth double_match
        area_weighting shares opprf ot_empty invalid_inputs near_threshold
        independent_roots subdivision seed_invariance)
    add_test(NAME ${case_name} COMMAND prism_s2_tests ${case_name})
endforeach()
add_test(NAME experiment_cli COMMAND prism_s2_experiment)
add_test(NAME variable_experiment_smoke COMMAND prism_s2_variable_experiments
    --experiment comparison --repetitions 1 --warmup 0)
add_test(NAME experiment_custom_cli COMMAND prism_s2_experiment
    --scenario multi_round --rho 0.75 --max-depth 2 --seed 42)
add_test(NAME experiment_invalid_cli COMMAND prism_s2_experiment --rho nan)
set_tests_properties(experiment_invalid_cli PROPERTIES WILL_FAIL TRUE)

include(cmake/RealCrypto.cmake)
include(cmake/S2Dataset.cmake)
