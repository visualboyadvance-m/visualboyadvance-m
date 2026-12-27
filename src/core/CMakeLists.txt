add_compile_definitions(${VBAM_FRONTEND_DEFINITIONS})

add_subdirectory(apu)
add_subdirectory(base)
add_subdirectory(fex)

# The vbam-core target contains both the Game Boy and Game Boy Advance
# emulators. These should be broken down into 2 separate targets. The issue lies
# with the Link and Sound emulation, which are tangled together between the two
# systems.
add_library(vbam-core STATIC)

target_sources(vbam-core
    PRIVATE
    # Game Boy
    gb/internal/gbCodes.h
    gb/internal/gbCodesCB.h
    gb/gb.cpp
    gb/gbCartData.cpp
    gb/gbCheats.cpp
    gb/gbDis.cpp
    gb/gbGfx.cpp
    gb/gbGlobals.cpp
    gb/gbMemory.cpp
    gb/gbPowerOn.cpp
    gb/gbPrinter.cpp
    gb/gbSGB.cpp
    gb/gbSound.cpp

    # Game Boy Advance
    # Built with flex -o debugger-expr-lex.cpp -P dexp_ debugger-expr.l
    gba/debugger-expr-lex.cpp
    # Built with bison -L c -o debugger-expr-yacc.cpp -H -p dexp_ debugger-expr.y
    # The yyerrorlab label handler was manually commented out to silence a
    # compiler warning.
    gba/debugger-expr-yacc.cpp
    gba/gba.cpp
    gba/gbaCpuArm.cpp
    gba/gbaCpuArmDis.cpp
    gba/gbaCpuThumb.cpp
    gba/gbaCheats.cpp
    gba/gbaCheatSearch.cpp
    gba/gbaEeprom.cpp
    gba/gbaElf.cpp
    gba/gbaFlash.cpp
    gba/gbaGfx.cpp
    gba/gbaGlobals.cpp
    gba/gbaMgbaLog.cpp
    gba/gbaMode0.cpp
    gba/gbaMode1.cpp
    gba/gbaMode2.cpp
    gba/gbaMode3.cpp
    gba/gbaMode4.cpp
    gba/gbaMode5.cpp
    gba/gbaPrint.cpp
    gba/gbaRtc.cpp
    gba/gbaScheduler.cpp
    gba/gbaSound.cpp
    gba/internal/biosCalls.h
    gba/internal/gbaBios.cpp
    gba/internal/gbaBios.h
    gba/internal/joyBoot.h
    gba/internal/gbaEreader.cpp
    gba/internal/gbaEreader.h
    gba/internal/gbaSram.cpp
    gba/internal/gbaSram.h

    PUBLIC
    # Game Boy
    gb/gb.h
    gb/gbCartData.h
    gb/gbCheats.h
    gb/gbDis.h
    gb/gbGfx.h
    gb/gbGlobals.h
    gb/gbMemory.h
    gb/gbPrinter.h
    gb/gbSGB.h
    gb/gbSound.h

    # Game Boy Advance
    gba/gba.h
    gba/gbaCheats.h
    gba/gbaCheatSearch.h
    gba/gbaCpu.h
    gba/gbaCpuArmDis.h
    gba/gbaEeprom.h
    gba/gbaElf.h
    gba/gbaFlash.h
    gba/gbaGfx.h
    gba/gbaGlobals.h
    gba/gbaInline.h
    gba/gbaMgbaLog.h
    gba/gbaPrint.h
    gba/gbaRtc.h
    gba/gbaScheduler.h
    gba/gbaSound.h
)

# elfio
target_include_directories(vbam-core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/include
)

target_include_directories(vbam-core
    PUBLIC ${ZLIB_INCLUDE_DIR}
)

target_link_libraries(vbam-core
    PRIVATE vbam-core-apu vbam-fex nonstd-lib
    PUBLIC vbam-core-base ${ZLIB_LIBRARY}
)

if(ENABLE_DEBUGGER)
    target_sources(vbam-core
        PRIVATE
        gba/gbaRemote.cpp
        gba/internal/gbaBreakpoint.cpp
        gba/internal/gbaBreakpoint.h

        PUBLIC
        gba/gbaRemote.h
    )

    # gbaRemote.cpp uses winsock; link it here so consumers (including the
    # test runners) resolve the socket symbols even when ENABLE_LINK is OFF.
    if(WIN32)
        target_link_libraries(vbam-core PUBLIC ws2_32)
    endif()
endif()

if(ENABLE_LINK)
    target_sources(vbam-core
        PRIVATE
        gba/gbaLink.cpp
        gba/internal/gbaLinkStream.cpp
        gba/internal/gbaLinkStream.h
        gba/internal/gbaSockClient.cpp
        gba/internal/gbaSockClient.h
        gba/internal/linkBanner.h
        gba/internal/linkButtonsInternal.h
        gba/linkButtons.cpp
        gba/gbFourPlayer.cpp
        gba/linkRollback.cpp
        gba/linkRollbackCable.cpp
        gba/linkRollbackGB.cpp
        gba/linkRollbackGB4.cpp
        gba/linkRollbackLog.cpp
        gba/linkRollbackRfu.cpp
        gba/internal/gbFourPlayer.h
        gba/internal/linkGuess.h
        gba/internal/linkNormal.h
        gba/internal/linkRollback.h
        gba/internal/linkRollbackCable.h
        gba/internal/linkRollbackGB.h
        gba/internal/linkRollbackGB4.h
        gba/internal/linkRollbackLog.h
        gba/internal/linkRollbackRfu.h
        gba/linkUpnp.cpp

        PUBLIC
        gba/gbaLink.h
        gba/linkButtons.h
        gba/linkUpnp.h
    )

    # UPnP port mapping for the link server (a no-op stub without it).
    if(ENABLE_UPNP)
        target_link_libraries(vbam-core PRIVATE miniupnpc)
    endif()

    target_include_directories(vbam-core PRIVATE ${SFML_INCLUDE_DIR} ${SFML_INCLUDE_DIR}/SFML/Network ${SFML_INCLUDE_DIR}/SFML/System)

    target_link_libraries(vbam-core
        PRIVATE ${SFML_LIBRARIES}
    )

    # gbaLink.cpp holds the 1 ms multimedia timer resolution
    # (timeBeginPeriod/timeEndPeriod) while a link session is open.
    if(WIN32)
        target_link_libraries(vbam-core PRIVATE winmm)
    endif()

    # Add libintl.h (absent on platforms without gettext, e.g. the Android NDK)
    if(LIBINTL_INC)
        target_include_directories(vbam-core
            PRIVATE ${LIBINTL_INC}
        )
    endif()
    if(NLS_LIBS)
        target_link_libraries(vbam-core
            PRIVATE ${NLS_LIBS}
        )
    endif()
endif()

add_subdirectory(test)
