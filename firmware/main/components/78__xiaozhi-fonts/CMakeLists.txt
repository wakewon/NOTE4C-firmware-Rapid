idf_component_register(
    SRCS
        "src/cbin_font.c"
        "src/packed_font.cc"
        "src/font_zectrix_16_1.c"
        "src/font_zectrix_48_1.c"
        "src/weather_icons/weather_icons_16.c"
        "src/weather_icons/weather_icons_48.c"
        "src/fa_settings/fa_settings_16.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "src"
    PRIV_REQUIRES
        "lvgl"
)

# 为组件添加编译宏定义
target_compile_definitions(${COMPONENT_LIB} PUBLIC LV_LVGL_H_INCLUDE_SIMPLE)

# The Source Han faces are compiled from a repacked copy of the lv_font_conv
# output in src/ (see pack_font.py), which stays the source of truth.
idf_build_get_property(python PYTHON)
foreach(face SourceHanSansSC_Medium_slim SourceHanSansSC_Regular_slim)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/src/${face}.c")
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${face}_packed.c")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${python}" "${CMAKE_CURRENT_SOURCE_DIR}/pack_font.py" "${source}" "${output}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/pack_font.py" "${source}"
        COMMENT "Packing font ${face}"
        VERBATIM)
    target_sources(${COMPONENT_LIB} PRIVATE "${output}")
endforeach()
