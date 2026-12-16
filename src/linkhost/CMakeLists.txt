# vbam-link-host: the other player's game, for a link server in button press
# mode (src/core/gba/linkButtons.h, doc/link-protocol.md). The frontends
# start it from beside their own executable, so it is built into the same
# directory.
add_executable(vbam-link-host vbam-link-host.cpp)
target_link_libraries(vbam-link-host PRIVATE vbam-core ${SFML_LIBRARIES})
target_include_directories(vbam-link-host PRIVATE
    ${CMAKE_SOURCE_DIR}/src ${SFML_INCLUDE_DIR}
    ${SFML_INCLUDE_DIR}/SFML/Network ${SFML_INCLUDE_DIR}/SFML/System)
set_target_properties(vbam-link-host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

if(WIN32)
    target_link_libraries(vbam-link-host PRIVATE ws2_32)
endif()

if(APPLE)
    if(NOT LIBICONV_LIB)
        find_library(LIBICONV_LIB NAMES libiconv iconv)
    endif()
    target_link_libraries(vbam-link-host PRIVATE
        "-framework CoreFoundation" ${LIBICONV_LIB})
endif()

if(NOT APPLE)
    install(TARGETS vbam-link-host RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
