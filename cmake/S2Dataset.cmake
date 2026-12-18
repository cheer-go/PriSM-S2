set(PRISM_S2_SOURCE "${PROJECT_SOURCE_DIR}/third_party/src/s2geometry-0.10.0"
    CACHE PATH "Project-local Google S2 source")
set(PRISM_S2_LIBRARY "${PROJECT_SOURCE_DIR}/build/s2/libs2.a"
    CACHE FILEPATH "Locally built Google S2 static library")
set(PRISM_ABSL_PREFIX "${PROJECT_SOURCE_DIR}/third_party/local/usr"
    CACHE PATH "Project-local Abseil development files")
if(EXISTS "${PRISM_S2_LIBRARY}" AND EXISTS "${PRISM_S2_SOURCE}/src/s2/s2polygon.h")
    find_package(absl REQUIRED CONFIG PATHS "${PRISM_ABSL_PREFIX}/lib/x86_64-linux-gnu/cmake/absl"
        NO_DEFAULT_PATH)
    find_package(OpenSSL REQUIRED)
    add_executable(prism_s2_geography src/s2_dataset_geometry.cpp)
    target_include_directories(prism_s2_geography SYSTEM PRIVATE
        "${PRISM_S2_SOURCE}/src" "${PRISM_ABSL_PREFIX}/include")
    target_link_libraries(prism_s2_geography PRIVATE "${PRISM_S2_LIBRARY}" OpenSSL::Crypto
        absl::base absl::btree absl::config absl::core_headers absl::dynamic_annotations
        absl::endian absl::fixed_array absl::flat_hash_map absl::flat_hash_set absl::hash
        absl::inlined_vector absl::int128 absl::log_severity absl::memory absl::span
        absl::str_format absl::strings absl::type_traits absl::utility Threads::Threads)
    target_compile_options(prism_s2_geography PRIVATE -Wall -Wextra -Wpedantic)
endif()
