# miniupnpc, the UPnP IGD client library, built as a static library for the
# link server's port mapping and the link dialog's public address
# (ENABLE_UPNP). See README.md for the version and where it came from.
#
# Only the library is vendored: upstream's CMakeLists.txt, the upnpc and
# listdevices programs, the tests and their data, the Python, Java and MSVC
# project files are dropped. The sources that remain are unmodified; the
# definitions below are the ones upstream's CMakeLists.txt sets for them.

# VBA-M's own definitions are inherited from the parent directory, and they do
# not belong on this code: UNICODE would point its FormatMessage and the like
# at the wide API, and the Windows version macros are set again below the way
# upstream sets them. The compile options stay (target CPU, optimization,
# LTO, stack protector); only the warnings are silenced, since this is
# upstream's code and a warning in it would fail a -Werror build.
set_property(DIRECTORY PROPERTY COMPILE_DEFINITIONS "")

set(MINIUPNPC_VERSION 2.3.5)

# miniupnpcstrings.h: the OS and version strings sent in the SSDP and SOAP
# requests' User-Agent/Server headers. Upstream fills it from the project.
set(PROJECT_VERSION ${MINIUPNPC_VERSION})
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/miniupnpcstrings.h.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/miniupnpcstrings.h
)

add_library(miniupnpc STATIC
    src/addr_is_reserved.c
    src/connecthostport.c
    src/igd_desc_parse.c
    src/minisoap.c
    src/minissdpc.c
    src/miniupnpc.c
    src/miniwget.c
    src/minixml.c
    src/portlistingparse.c
    src/receivedata.c
    src/upnpcommands.c
    src/upnpdev.c
    src/upnperrors.c
    src/upnpreplyparse.c
)

target_include_directories(miniupnpc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR}
)

target_compile_definitions(miniupnpc PUBLIC MINIUPNP_STATICLIB)

if(WIN32)
    # XP or later, for getnameinfo and friends; addr_is_reserved.c brings
    # its own inet_pton below Vista.
    target_compile_definitions(miniupnpc PRIVATE _WIN32_WINNT=0x0501)
    target_link_libraries(miniupnpc PUBLIC ws2_32 iphlpapi)
else()
    target_compile_definitions(miniupnpc PRIVATE
        MINIUPNPC_SET_SOCKET_TIMEOUT
        MINIUPNPC_GET_SRC_ADDR
        _BSD_SOURCE
        _DEFAULT_SOURCE
    )
    if(NOT APPLE AND NOT CMAKE_SYSTEM_NAME MATCHES ".*BSD"
       AND NOT CMAKE_SYSTEM_NAME STREQUAL "DragonFly"
       AND NOT CMAKE_SYSTEM_NAME STREQUAL "SunOS")
        target_compile_definitions(miniupnpc PRIVATE _XOPEN_SOURCE=600)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "NetBSD")
        target_compile_definitions(miniupnpc PRIVATE _NETBSD_SOURCE)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "SunOS")
        target_link_libraries(miniupnpc PUBLIC socket nsl resolv)
    elseif(HAIKU)
        target_link_libraries(miniupnpc PUBLIC network)
    endif()
endif()

if(APPLE)
    target_compile_definitions(miniupnpc PRIVATE _DARWIN_C_SOURCE)
endif()

if(MSVC)
    target_compile_definitions(miniupnpc PRIVATE
        _CRT_SECURE_NO_WARNINGS
        _WINSOCK_DEPRECATED_NO_WARNINGS
    )
    # /W0 on top of the inherited /W4 would warn about the override itself.
    # The target took its copy of the directory's options in add_library(), so
    # they have to be removed from the target.
    get_target_property(_miniupnpc_options miniupnpc COMPILE_OPTIONS)
    list(REMOVE_ITEM _miniupnpc_options /W4 /WX)
    list(APPEND _miniupnpc_options /W0)
    set_target_properties(miniupnpc PROPERTIES
        COMPILE_OPTIONS "${_miniupnpc_options}"
    )
else()
    target_compile_options(miniupnpc PRIVATE -w)
endif()

set_target_properties(miniupnpc PROPERTIES POSITION_INDEPENDENT_CODE ON)
