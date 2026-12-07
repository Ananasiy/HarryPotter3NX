add_library(hp3_rt STATIC rt.c loader.c overrides_crt.c overrides_core.c overrides_engine.c overrides_launch.c
            ovr_orig_weak.c vmem.c heap.c process.c hle/vfs.c)
if(NINTENDO_SWITCH)
  target_sources(hp3_rt PRIVATE ${PROJECT_SOURCE_DIR}/platform/switch/mem.c)
endif()
if(SNX_PIN)
  # Единая копия rt_icall_slow и пул pin_wrap_* в pinned-ABI (x19–x28), чтобы не дублировать их в каждом .c build/gen/
  target_sources(hp3_rt PRIVATE icall_pin.c)
  set_source_files_properties(icall_pin.c PROPERTIES COMPILE_OPTIONS "-ffixed-x28")
endif()
target_include_directories(hp3_rt PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(hp3_rt PUBLIC m)
if(TARGET hp3_platform)
  target_link_libraries(hp3_platform PUBLIC hp3_rt)
endif()

# HLE Win32: объектная библиотека — сильные определения всегда попадают в сборку и перекрывают слабые
# заглушки build/gen/hle_stubs.c. Харнесс дифф-тестов её не линкует (там импорты — ловушки, как в unicorn).
add_library(hp3_hle OBJECT hle/hle.c hle/kernel32.c hle/kernel32_file.c hle/advapi32.c hle/user32.c hle/gdi32.c
            hle/com.c hle/ddraw.c hle/d3d8.c hle/d3d8_dev.c hle/d3d8_res.c hle/d3d8_ff.c hle/d3d8_ps.c hle/gl_cs.c
            hle/misc.c hle/wsock32.c hle/dinput8.c hle/overlay.c game/uobj.c game/menu.c game/potion.c game/rumble.c
            hle/bink.c hle/bink_audio.c hle/bink_video.c hle/openal.c hle/vorbisfile.c)
target_include_directories(hp3_hle PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(hp3_hle PUBLIC hp3_platform hp3_sdl2 hp3_audio hp3_font)  # D3D8 -> GL, окно SDL; OpenAL, vorbisfile; FreeType
