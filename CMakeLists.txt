cmake_minimum_required(VERSION 3.24)
project(hydro_model VERSION 0.2.0 LANGUAGES C CXX Fortran)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FortranCInterface)
FortranCInterface_VERIFY(CXX)
include(CTest)

add_library(hydro_core SHARED
    src/fortran/hydro_common.f90
    src/fortran/hydro_calibration.f90
    src/fortran/hydro_physics.f90
    src/fortran/hydro_xaj.f90
    src/fortran/hydro_hourly.f90
    src/fortran/hydro_hourly_fitted.f90
    src/fortran/hydro_dispatch.f90
)
set_target_properties(hydro_core PROPERTIES
    Fortran_MODULE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    VERSION ${PROJECT_VERSION}
    SOVERSION 0
    WINDOWS_EXPORT_ALL_SYMBOLS ON
)
target_include_directories(hydro_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
if(CMAKE_Fortran_COMPILER_ID STREQUAL "GNU")
    target_compile_options(hydro_core PRIVATE
        -std=f2008 -Wall -Wextra -Wimplicit-interface -ffree-line-length-none -frecursive
        "$<$<CONFIG:Debug>:-fcheck=all;-fbacktrace;-O0;-g>"
    )
endif()

include(FetchContent)
FetchContent_Declare(httplib_source
    URL https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.18.3.tar.gz
    URL_HASH SHA256=a0567bcd6c3fe5cef1b329b96245119047f876b49e06cc129a36a7a8dffe173e
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(json_source
    URL https://github.com/nlohmann/json/archive/refs/tags/v3.12.0.tar.gz
    URL_HASH SHA256=4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_GetProperties(httplib_source)
if(NOT httplib_source_POPULATED)
    FetchContent_Populate(httplib_source)
endif()
FetchContent_GetProperties(json_source)
if(NOT json_source_POPULATED)
    FetchContent_Populate(json_source)
endif()
find_package(Threads REQUIRED)
find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(LibArchive REQUIRED)
find_package(pugixml CONFIG REQUIRED)
find_path(LIBXLS_INCLUDE_DIR xls.h REQUIRED)
find_library(LIBXLS_LIBRARY xlsreader REQUIRED)
add_executable(hydro_model src/service/main.cpp src/service/data.cpp src/service/workflow.cpp src/service/hourly.cpp src/service/dispatch.cpp)
target_include_directories(hydro_model PRIVATE ${httplib_source_SOURCE_DIR}
    ${json_source_SOURCE_DIR}/single_include ${LIBXLS_INCLUDE_DIR})
target_link_libraries(hydro_model PRIVATE hydro_core Threads::Threads CURL::libcurl
    OpenSSL::Crypto LibArchive::LibArchive pugixml::pugixml ${LIBXLS_LIBRARY})
add_executable(reservoir_table_audit dataProcessing/reservoir_table_audit.cpp)
target_include_directories(reservoir_table_audit PRIVATE ${json_source_SOURCE_DIR}/single_include)
target_link_libraries(reservoir_table_audit PRIVATE OpenSSL::Crypto)
set(hydro_numerical_sources
    src/fortran/hydro_common.f90 src/fortran/hydro_calibration.f90
    src/fortran/hydro_physics.f90 src/fortran/hydro_xaj.f90
    include/hydro_core.h)
set(hydro_numerical_hashes "")
foreach(hydro_numerical_source IN LISTS hydro_numerical_sources)
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${hydro_numerical_source}" hydro_numerical_hash)
    string(APPEND hydro_numerical_hashes "${hydro_numerical_source}:${hydro_numerical_hash}\n")
endforeach()
string(SHA256 hydro_numerical_hash "${hydro_numerical_hashes}")
set(hydro_compatible_public_v010 "")
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/src/fortran/hydro_hourly.f90" hourly_hash)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/src/fortran/hydro_hourly_fitted.f90" fitted_hash)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/include/hydro_hourly.h" hourly_header_hash)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/include/hydro_hourly_fitted.h" fitted_header_hash)
if(hydro_numerical_hash STREQUAL "c0ffc0c65242f322fecbaf062e52878af1de9b3779a9e5dd556e18708751a986"
    AND hourly_hash STREQUAL "64c78b3a461408ed3dd0d16be050d21c72cd6ad4526055d9194495a3429d200d"
    AND fitted_hash STREQUAL "3fa3c07b7740835484dd28bd2e8078e656169ba24d7374b43faca67653c60963"
    AND hourly_header_hash STREQUAL "b423bbe3fcec13ff6c48529a71f25efb025ad8dbe867376a938ac7c857ed2c89"
    AND fitted_header_hash STREQUAL "47ba87f8dbf3b08eb3da6c824e7e01abc76d245bf24865d49e5eb40f1a31ee75")
    set(hydro_compatible_public_v010 "cbc61de36078753262700a13f1ee59ed563471575865589615bed8473b3e3bad")
endif()
set(hydro_behavior_sources ${hydro_numerical_sources}
    src/fortran/hydro_hourly.f90 include/hydro_hourly.h
    src/fortran/hydro_hourly_fitted.f90 include/hydro_hourly_fitted.h
    src/service/service.hpp src/service/data.cpp src/service/workflow.cpp src/service/hourly.cpp
    src/service/main.cpp src/service/dispatch.cpp src/fortran/hydro_dispatch.f90 include/hydro_dispatch.h)
set(hydro_behavior_hashes "")
foreach(hydro_behavior_source IN LISTS hydro_behavior_sources)
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${hydro_behavior_source}" hydro_behavior_hash)
    string(APPEND hydro_behavior_hashes "${hydro_behavior_source}:${hydro_behavior_hash}\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${hydro_behavior_source}")
endforeach()
string(SHA256 hydro_implementation_hash "${hydro_behavior_hashes}")
target_compile_definitions(hydro_model PRIVATE
    HYDRO_VERSION="${PROJECT_VERSION}"
    HYDRO_COMPATIBLE_PUBLIC_V010_SHA256="${hydro_compatible_public_v010}"
    HYDRO_IMPLEMENTATION_SHA256="${hydro_implementation_hash}"
    HYDRO_NUMERICAL_SHA256="${hydro_numerical_hash}"
    HYDRO_COMPILER_VERSION="${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}/Fortran-${CMAKE_Fortran_COMPILER_VERSION}")

if(BUILD_TESTING)
    add_test(NAME dispatch_table_audit COMMAND reservoir_table_audit
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/data/discharge_demo_single.csv"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/data/discharge_demo_provenance.json")
    add_executable(test_dispatch tests/test_dispatch.cpp)
    target_link_libraries(test_dispatch PRIVATE hydro_core)
    add_test(NAME dispatch_numerics COMMAND test_dispatch)
    add_executable(test_dispatch_http tests/test_dispatch_http.cpp)
    target_include_directories(test_dispatch_http PRIVATE ${httplib_source_SOURCE_DIR} ${json_source_SOURCE_DIR}/single_include)
    target_link_libraries(test_dispatch_http PRIVATE hydro_core Threads::Threads)
    if(WIN32)
        target_link_libraries(test_dispatch_http PRIVATE ws2_32)
    endif()
    add_test(NAME dispatch_http COMMAND test_dispatch_http "$<TARGET_FILE:hydro_model>" "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/dispatch-http-artifacts")
    set_tests_properties(dispatch_http PROPERTIES TIMEOUT 180)
    add_executable(test_c_abi tests/test_c_abi.c)
    target_link_libraries(test_c_abi PRIVATE hydro_core)
    if(NOT WIN32)
        target_link_libraries(test_c_abi PRIVATE m)
    endif()
    add_test(NAME c_abi COMMAND test_c_abi)
    add_executable(test_numerics tests/test_numerics.cpp)
    target_link_libraries(test_numerics PRIVATE hydro_core)
    add_test(NAME numerical_modules COMMAND test_numerics)
    add_executable(test_xaj_daily tests/test_xaj_daily.cpp)
    target_link_libraries(test_xaj_daily PRIVATE hydro_core)
    add_test(NAME xaj_daily COMMAND test_xaj_daily)
    add_executable(test_xaj_hourly tests/test_xaj_hourly.cpp)
    target_link_libraries(test_xaj_hourly PRIVATE hydro_core)
    add_test(NAME xaj_hourly COMMAND test_xaj_hourly)
    add_executable(test_xaj_sources tests/test_xaj_sources.f90)
    target_include_directories(test_xaj_sources PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/modules")
    target_link_libraries(test_xaj_sources PRIVATE hydro_core)
    add_test(NAME xaj_source_balance COMMAND test_xaj_sources)
    set_tests_properties(c_abi numerical_modules PROPERTIES TIMEOUT 120)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND AND NOT WIN32)
        add_test(NAME http_api COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_api.py"
            "$<TARGET_FILE:hydro_model>" "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME public_examples COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_examples.py"
            "$<TARGET_FILE:hydro_model>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(http_api PROPERTIES TIMEOUT 180)
        set_tests_properties(public_examples PROPERTIES TIMEOUT 180)
    endif()
endif()

install(TARGETS hydro_core hydro_model reservoir_table_audit RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
install(FILES include/hydro_core.h DESTINATION include)
install(FILES include/hydro_hourly.h DESTINATION include)
install(FILES include/hydro_hourly_fitted.h DESTINATION include)
install(FILES include/hydro_dispatch.h DESTINATION include)
