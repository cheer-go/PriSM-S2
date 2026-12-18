# libOTe 2.2 is already installed locally; never fetch or alter it implicitly.
set(PRISM_LIBOTE_PREFIX "$ENV{HOME}/libOTe/out/install/linux" CACHE PATH
    "Existing libOTe 2.2 installation (SimplestOT, SoftSpokenOT, coproto Boost)")
list(PREPEND CMAKE_PREFIX_PATH "${PRISM_LIBOTE_PREFIX}")
find_package(libOTe REQUIRED CONFIG)
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PRISM_SODIUM REQUIRED IMPORTED_TARGET libsodium)

set(PRISM_VOLEPSI_SOURCE
    "${PROJECT_SOURCE_DIR}/third_party/volepsi"
    CACHE PATH "volePSI source; only its Paxos OKVS headers are used")
if(NOT EXISTS "${PRISM_VOLEPSI_SOURCE}/volePSI/Paxos.h")
    message(FATAL_ERROR "Provided Paxos OKVS source missing: ${PRISM_VOLEPSI_SOURCE}")
endif()

add_library(prism_real_crypto
    src/crypto/session.cpp
    src/crypto/opprf.cpp
    src/crypto/sharing.cpp
    src/crypto/party.cpp)
# Installed libOTe requires C++20. The geometry/oracle target remains C++17.
set_target_properties(prism_real_crypto PROPERTIES CXX_STANDARD 20)
target_compile_features(prism_real_crypto PUBLIC cxx_std_20)
target_include_directories(prism_real_crypto PUBLIC include)
target_include_directories(prism_real_crypto SYSTEM PRIVATE "${PRISM_VOLEPSI_SOURCE}")
target_link_libraries(prism_real_crypto PUBLIC prism_geometry oc::libOTe
    PkgConfig::PRISM_SODIUM Threads::Threads)
target_compile_options(prism_real_crypto PRIVATE -Wall -Wextra -Wpedantic)

add_executable(prism_s2_party src/crypto/party_main.cpp)
set_target_properties(prism_s2_party PROPERTIES CXX_STANDARD 20)
target_link_libraries(prism_s2_party PRIVATE prism_real_crypto)
target_compile_options(prism_s2_party PRIVATE -Wall -Wextra -Wpedantic)

# Default experiment path executes independent Q/R processes with real protocols.
add_executable(prism_s2_experiment src/experiment_main.cpp)
target_compile_definitions(prism_s2_experiment PRIVATE
    PRISM_PYTHON="${Python3_EXECUTABLE}"
    PRISM_RUNNER="${PROJECT_SOURCE_DIR}/scripts/run_crypto_experiment.py")

foreach(case_name IN ITEMS complete_inside complete_outside high_coverage low_coverage
        multi_round max_depth_rejection threshold_equal custom_rho zero_depth
        near_threshold ot_empty area_weighting independent_roots components
        session_mismatch)
    add_test(NAME real_${case_name} COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/scripts/run_crypto_experiment.py"
        --party-executable "$<TARGET_FILE:prism_s2_party>" --test "${case_name}")
    set_tests_properties(real_${case_name} PROPERTIES TIMEOUT 120)
endforeach()

# Supplementary experiment smoke test: exercises both stopping modes, mode
# mismatch rejection, one payload OT per party, and paired payload/decision
# validation on one historical boundary case.
set(prism_historical_baseline
    "${PROJECT_SOURCE_DIR}/experiment_results/variable_experiments_archive/baseline_metr_la_s2")
if(EXISTS "${prism_historical_baseline}/raw_runs.csv" AND
   EXISTS "${prism_historical_baseline}/prepared/geometry_oracle.csv")
    add_test(NAME supplementary_refinement_smoke COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/scripts/run_supplementary_experiments.py"
        --skip-area-search --refinement-limit 1 --repetitions 1
        --output "${PROJECT_BINARY_DIR}/supplementary_refinement_smoke")
    set_tests_properties(supplementary_refinement_smoke PROPERTIES TIMEOUT 180)
endif()
