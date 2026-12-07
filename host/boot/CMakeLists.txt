# Main game launcher: loads all recompiled HP3 PE modules, runs DllMain in dependency order, enters hppoa.exe.
set(boot_mods "")
set(boot_libs "")
foreach(s ${HP3_GEN_STEMS})
  if(TARGET hp3_gen_${s})
    list(APPEND boot_mods "&mod_${s}")
    list(APPEND boot_libs hp3_gen_${s})
  endif()
endforeach()
if(NOT boot_mods OR NOT TARGET hp3_gen_hle_stubs OR NOT TARGET hp3_rt OR NOT TARGET hp3_hle)
  return()
endif()

set(content "#pragma once\n#include \"runtime/loader.h\"\n")
foreach(m ${boot_mods})
  string(REPLACE "&" "" d "${m}")
  string(APPEND content "extern const rt_module_desc ${d};\n")
endforeach()
string(REPLACE ";" ", " mods_list "${boot_mods}")
string(APPEND content "static const rt_module_desc *const boot_modules[] = {${mods_list}, 0};\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/boot_modules.h.tmp" "${content}")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/boot_modules.h.tmp" "${CMAKE_CURRENT_BINARY_DIR}/boot_modules.h" COPYONLY)

# Иконка NRO создаётся локально из заставки игры (tools/make_icon.sh) один раз при конфигурации
set(boot_icon "${PROJECT_SOURCE_DIR}/build/icon/hp3.jpg")
if(NINTENDO_SWITCH AND NOT EXISTS "${boot_icon}")
  execute_process(COMMAND sh "${PROJECT_SOURCE_DIR}/tools/make_icon.sh" "${boot_icon}" RESULT_VARIABLE icon_rc)
endif()
set(boot_title "Harry Potter 3 NX")

hp3_add_app(hp3_boot TITLE "${boot_title}" ICON "${boot_icon}"
            SOURCES main.c input.c rumble_mix.c prof.c config.c $<TARGET_OBJECTS:hp3_hle>
            LIBS ${boot_libs} hp3_gen_hle_stubs hp3_rt hp3_platform hp3_sdl2 hp3_audio hp3_font)
target_include_directories(hp3_boot PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Optional hot-function section ordering for Switch A57 I-cache/TLB locality (tools/probe/hotorder.py)
set(SNX_SECTION_ORDER "${PROJECT_SOURCE_DIR}/build/hot_order.ld" CACHE FILEPATH "Section ordering file for ld (Switch)")
if(NINTENDO_SWITCH AND EXISTS "${SNX_SECTION_ORDER}")
  target_link_options(hp3_boot PRIVATE "-Wl,--section-ordering-file=${SNX_SECTION_ORDER}")
  set_property(TARGET hp3_boot APPEND PROPERTY LINK_DEPENDS "${SNX_SECTION_ORDER}")
endif()
if(SNX_VARIANT STREQUAL "rus")
  target_compile_definitions(hp3_boot PRIVATE SNX_VARIANT_RUS)
endif()
