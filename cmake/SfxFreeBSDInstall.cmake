# Install a self-contained FreeBSD board payload. Destinations are relative so
# CMake can apply both the selected install prefix and the packager's DESTDIR.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "/usr/local/spitfire-x" CACHE PATH "Spitfire-X board prefix" FORCE)
endif()
set(SFX_FREEBSD_STARTER_SOURCE_DIR "" CACHE PATH "Source of the FreeBSD starter door configuration")
set(SFX_FREEBSD_DOS_DIR "" CACHE PATH "Directory containing the FreeBSD DOS bridge and its license")
set(SFX_FREEBSD_STOCK_ASSET_DIR "" CACHE PATH "Pinned supplementary release artwork and notices")

install(CODE "set(CMAKE_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)")
install(TARGETS SFXRuntime SFXWeb RUNTIME DESTINATION bin
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
install(TARGETS SFXFileTransfer SFXQWKTransfer RUNTIME DESTINATION bin/tools
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)

set(sfx_unix_inputs "${CMAKE_CURRENT_SOURCE_DIR}/distribution/linux/package-inputs.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sfx_unix_inputs}")
file(READ "${sfx_unix_inputs}" sfx_stock)
string(JSON sfx_install_version GET "${sfx_stock}" version)
string(JSON sfx_stock_count LENGTH "${sfx_stock}" files)
math(EXPR sfx_stock_last "${sfx_stock_count} - 1")
foreach(index RANGE 0 ${sfx_stock_last})
    string(JSON entry GET "${sfx_stock}" files ${index})
    string(JSON path GET "${entry}" path)
    string(JSON kind GET "${entry}" kind)
    if(path MATCHES "^docs/doors/" AND kind STREQUAL "asset" AND SFX_FREEBSD_STOCK_ASSET_DIR)
        set(input "${SFX_FREEBSD_STOCK_ASSET_DIR}/${path}")
        string(JSON digest GET "${entry}" sha256)
        file(SHA256 "${input}" actual)
        if(NOT actual STREQUAL digest)
            message(FATAL_ERROR "FreeBSD install asset checksum mismatch: ${path}")
        endif()
    elseif(kind STREQUAL "source" AND
            (path MATCHES "^(spitfire-x|prepare-sfx|sfx-top|bin/sfx-top)$" OR
             path MATCHES "^(bin/tzdata|config|display|web|docs)/") AND
            NOT path MATCHES "^docs/thirdparty/clamav/")
        string(JSON input GET "${entry}" input)
        set(input "${CMAKE_CURRENT_SOURCE_DIR}/${input}")
    else()
        continue()
    endif()

    string(JSON mode GET "${entry}" mode)
    set(permissions OWNER_READ OWNER_WRITE)
    if(mode MATCHES "^07")
        list(APPEND permissions OWNER_EXECUTE)
    endif()
    if(mode STREQUAL "0644" OR mode STREQUAL "0755")
        list(APPEND permissions GROUP_READ WORLD_READ)
    endif()
    if(mode STREQUAL "0755")
        list(APPEND permissions GROUP_EXECUTE WORLD_EXECUTE)
    endif()
    get_filename_component(dir "${path}" DIRECTORY)
    get_filename_component(leaf "${path}" NAME)
    if(dir STREQUAL "")
        set(dir ".")
    endif()
    install(FILES "${input}" DESTINATION "${dir}" RENAME "${leaf}" PERMISSIONS ${permissions})
endforeach()

if(SFX_FREEBSD_STARTER_DIR)
    foreach(door IN ITEMS sfxguess32 newswire-x-rss)
        install(PROGRAMS "${SFX_FREEBSD_STARTER_DIR}/${door}" DESTINATION "doors/${door}"
            PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    endforeach()
    if(SFX_FREEBSD_STARTER_SOURCE_DIR)
        install(FILES
            "${SFX_FREEBSD_STARTER_SOURCE_DIR}/newswire-x-rss/config/newsfeeds.json"
            "${SFX_FREEBSD_STARTER_SOURCE_DIR}/newswire-x-rss/config/cacert.pem"
            DESTINATION doors/newswire-x-rss/config PERMISSIONS OWNER_READ OWNER_WRITE)
    endif()
endif()

if(SFX_FREEBSD_DOS_DIR)
    install(PROGRAMS "${SFX_FREEBSD_DOS_DIR}/sfx-dos-door" "${SFX_FREEBSD_DOS_DIR}/libdosbox.so.2"
        DESTINATION bin/tools PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    install(FILES "${SFX_FREEBSD_DOS_DIR}/COPYING" DESTINATION docs/thirdparty/libdosbox
        RENAME copying PERMISSIONS OWNER_READ OWNER_WRITE)
endif()

set(VERSION "${sfx_install_version}")
configure_file(distribution/freebsd/README.txt "${CMAKE_CURRENT_BINARY_DIR}/freebsd-readme.txt" @ONLY)
unset(VERSION)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/freebsd-readme.txt" DESTINATION . RENAME readme.txt
    PERMISSIONS OWNER_READ OWNER_WRITE)
