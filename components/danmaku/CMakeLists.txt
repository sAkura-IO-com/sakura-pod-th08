set(DM_ASSETS "${CMAKE_CURRENT_SOURCE_DIR}/assets/game_pack.bin")

idf_component_register(
    SRCS
        "src/dm_gfx.cpp"
        "src/dm_game.cpp"
        "src/dm_stage1.cpp"
        "src/dm_ecl.cpp"
        "src/dm_anm.cpp"
        "src/dm_shots.cpp"
        "src/dm_save.cpp"
        "src/dm_pack.cpp"
    INCLUDE_DIRS
        "include"
    REQUIRES
        esp_timer
    PRIV_REQUIRES
        esp_psram
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    -fno-strict-aliasing
    -ffast-math
    -Wno-error
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-unused-parameter>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-sign-compare>
)

# The sprite pack is generated locally from the user's own copy of th08.dat:
#   python tools/th08_game_pack.py th08.dat
# Building without it still works; the app reports that the pack is missing.
if(EXISTS "${DM_ASSETS}")
    target_add_binary_data(${COMPONENT_LIB} "${DM_ASSETS}" BINARY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE DM_HAS_PACK=1)
    message(STATUS "danmaku: embedding local sprite pack")
else()
    message(STATUS "danmaku: no local sprite pack (run tools/th08_game_pack.py)")
endif()
