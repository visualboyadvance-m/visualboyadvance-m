if(NOT ENABLE_SDL)
    return()
endif()

add_compile_definitions(${VBAM_FRONTEND_DEFINITIONS})

# Define the vbam executable (or object library in COMPILE_ONLY mode).
if(COMPILE_ONLY)
    add_library(vbam OBJECT)
else()
    add_executable(vbam WIN32)
endif()

target_sources(vbam
    PRIVATE
    audio_sdl.cpp
    audio_sdl.h
    ConfigManager.cpp
    ConfigManager.h
    dictionary.c
    dictionary.h
    expr.cpp
    expr.cpp.h
    exprNode.cpp
    exprNode.h
    expr-lex.cpp
    filters.cpp
    filters.h
    iniparser.c
    iniparser.h
    inputSDL.cpp
    inputSDL.h
    SDL.cpp
)
# Functions the libraries import and Windows XP does not have.
if(WINXP)
    target_sources(vbam PRIVATE ${CMAKE_SOURCE_DIR}/src/winxp/registry-compat.c)
endif()

if(ENABLE_SDL3)
    target_compile_definitions(vbam PRIVATE ENABLE_SDL3)
endif()

target_compile_definitions(vbam PRIVATE YY_NO_INPUT)

# These are pre-generated bison/flex files; suppress warnings on MSVC.
if(MSVC)
    set_source_files_properties(
        expr.cpp
        expr-lex.cpp
        PROPERTIES COMPILE_FLAGS "/wd4702 /wd4244 /wd4267 /wd4003"
    )
endif()

if(MSVC)
    # We should probably use an external library for this.
    target_sources(vbam
        PRIVATE
        ${CMAKE_SOURCE_DIR}/win32-deps/msvc/getopt.c
        ${CMAKE_SOURCE_DIR}/win32-deps/msvc/getopt.h
    )
elseif(DOS)
    # DJGPP's libc has no getopt_long(), and its libstdc++ wants Pth wrappers.
    target_sources(vbam
        PRIVATE
        dos-libstdcxx-shims.c
        getopt.c
        getopt.h
    )
    target_link_libraries(vbam -lssp) 
endif()

if(ENABLE_LIRC)
    set(LIRC_CLIENT_LIBRARY lirc_client)
endif()

if(ENABLE_SDL3)
    target_include_directories(vbam
        PRIVATE ${SDL3_INCLUDE_DIRS}
    )
else()
    target_include_directories(vbam
        PRIVATE ${SDL2_INCLUDE_DIRS}
    )
endif()

if(COMPILE_ONLY)
    target_link_libraries(vbam PUBLIC nonstd-lib vbam-sdl-motion)
else()
    target_link_libraries(vbam nonstd-lib vbam-sdl-motion)
endif()

if(NOT COMPILE_ONLY)
    target_link_libraries(vbam
        vbam-core
        vbam-components-draw-text
        vbam-components-filters
        vbam-components-filters-agb
        vbam-components-filters-cgb
        vbam-components-filters-interframe
        vbam-components-user-config
        ${OPENGL_LIBRARIES}
        ${VBAM_SDL_LIBS}
    )

    if(WIN32)
        if(ENABLE_SDL3)
            target_link_libraries(vbam ${SDL3_LIBRARY})
        else()
            target_link_libraries(vbam ${SDL2_LIBRARY} ${SDL2MAIN_LIBRARY})
        endif()
    endif()

    if(ENABLE_LIRC)
        target_link_libraries(vbam lirc_client)
    endif()

    if(WIN32)
        target_link_libraries(vbam wsock32 ws2_32 winmm version imm32)
    endif()
endif()

if(ENABLE_LIRC)
    target_compile_definitions(vbam PUBLIC VBAM_ENABLE_LIRC)
endif()

# Installation scripts.
if(NOT COMPILE_ONLY)
    install(
        PROGRAMS ${PROJECT_BINARY_DIR}/vbam${CMAKE_EXECUTABLE_SUFFIX}
        DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(
        FILES ${CMAKE_CURRENT_LIST_DIR}/vbam.cfg-example
        DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}
        RENAME vbam.cfg
    )

    if(UNIX)
        # man pages.
        install(FILES ${CMAKE_CURRENT_LIST_DIR}/vbam.6 DESTINATION ${CMAKE_INSTALL_MANDIR}/man6)
    endif()
endif()
