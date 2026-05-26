set(COMPONENT_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(COMPONENT_REQUIRES json 78__xiaozhi-fonts)

idf_component_register(
    SRCS
        "src/emote_gen_player.c"
        "src/emote_gen_player_assets.c"
    INCLUDE_DIRS "include"
    REQUIRES ${COMPONENT_REQUIRES}
)
