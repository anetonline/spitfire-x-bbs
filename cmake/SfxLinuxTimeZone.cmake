set(SFX_CCTZ_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cctz/2.5")
set(SFX_CLDR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cldr/48")
foreach(root IN ITEMS "${SFX_CCTZ_ROOT}" "${SFX_CLDR_ROOT}")
    file(READ "${root}/SOURCE.json" manifest)
    string(JSON count LENGTH "${manifest}" files)
    math(EXPR last "${count}-1")
    foreach(index RANGE 0 ${last})
        string(JSON path GET "${manifest}" files ${index} path)
        string(JSON expected GET "${manifest}" files ${index} sha256)
        file(SHA256 "${root}/${path}" actual)
        if(NOT actual STREQUAL expected)
            message(FATAL_ERROR "Pinned timezone input changed: ${path}")
        endif()
    endforeach()
endforeach()
# Use an installed CCTZ when provided by the build host. The pinned static
# copy keeps isolated source builds and standalone packages self-contained.
option(SFX_PREFER_SYSTEM_CCTZ "Use an installed CCTZ package when available" ON)
if(SFX_PREFER_SYSTEM_CCTZ)
    find_package(cctz 2.5 CONFIG QUIET)
endif()
if(NOT TARGET cctz::cctz)
    set(cctz_source "${SFX_CCTZ_ROOT}/source")
    add_library(sfx_cctz STATIC
        "${cctz_source}/src/civil_time_detail.cc"
        "${cctz_source}/src/time_zone_fixed.cc"
        "${cctz_source}/src/time_zone_format.cc"
        "${cctz_source}/src/time_zone_if.cc"
        "${cctz_source}/src/time_zone_impl.cc"
        "${cctz_source}/src/time_zone_info.cc"
        "${cctz_source}/src/time_zone_libc.cc"
        "${cctz_source}/src/time_zone_lookup.cc"
        "${cctz_source}/src/time_zone_posix.cc"
        "${cctz_source}/src/zone_info_source.cc")
    target_include_directories(sfx_cctz SYSTEM PUBLIC "${cctz_source}/include")
    target_compile_features(sfx_cctz PUBLIC cxx_std_17)
    target_link_libraries(sfx_cctz PUBLIC Threads::Threads)
    set_target_properties(sfx_cctz PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(cctz::cctz ALIAS sfx_cctz)
endif()
