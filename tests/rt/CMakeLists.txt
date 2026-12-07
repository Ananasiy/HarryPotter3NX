# Synthetic runtime & HLE unit tests (no game files required)
add_executable(rep_test rep_test.c)
target_include_directories(rep_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(rep_test PRIVATE hp3_rt)

add_executable(fist_test fist_test.c)
target_include_directories(fist_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(fist_test PRIVATE hp3_rt)
# rep_test and fist_test include runtime/gen_rt.h after system headers; undef SNX_PIN if enabled on GCC
target_compile_options(rep_test PRIVATE -USNX_PIN)
target_compile_options(fist_test PRIVATE -USNX_PIN)

add_executable(crand_test crand_test.c)
target_include_directories(crand_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(crand_test PRIVATE hp3_rt)

add_executable(qsort_test qsort_test.c)
target_include_directories(qsort_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(qsort_test PRIVATE hp3_rt)

add_executable(perf_ovr_test perf_ovr_test.c)
target_include_directories(perf_ovr_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(perf_ovr_test PRIVATE hp3_rt)

add_executable(vmem_test vmem_test.c)
target_include_directories(vmem_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(vmem_test PRIVATE hp3_rt)

add_executable(heap_test heap_test.c)
target_include_directories(heap_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(heap_test PRIVATE hp3_rt)

add_executable(clock_scale_test clock_scale_test.c)
target_include_directories(clock_scale_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(clock_scale_test PRIVATE hp3_rt)

add_executable(nxfps_test nxfps_test.c ${PROJECT_SOURCE_DIR}/platform/switch/nxfps.c)
target_include_directories(nxfps_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(nxfps_test PRIVATE m)

add_executable(wfile_test wfile_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(wfile_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(wfile_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(bink_test bink_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(bink_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(bink_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(d3d8_ps_test d3d8_ps_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(d3d8_ps_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(d3d8_ps_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(d3d8_cs_test d3d8_cs_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(d3d8_cs_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(d3d8_cs_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(d3d8_modes_test d3d8_modes_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(d3d8_modes_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(d3d8_modes_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(camera_aspect_test camera_aspect_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(camera_aspect_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(camera_aspect_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(hud_aspect_test hud_aspect_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(hud_aspect_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(hud_aspect_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(input_ui_test input_ui_test.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(input_ui_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(input_ui_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(config_test config_test.c ${PROJECT_SOURCE_DIR}/host/boot/config.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(config_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(config_test PRIVATE hp3_hle hp3_rt hp3_platform)

add_executable(rumble_test rumble_test.c ${PROJECT_SOURCE_DIR}/host/boot/rumble_mix.c $<TARGET_OBJECTS:hp3_hle>)
target_include_directories(rumble_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(rumble_test PRIVATE hp3_hle hp3_rt hp3_platform)

foreach(test rep_test fist_test crand_test qsort_test perf_ovr_test vmem_test heap_test clock_scale_test nxfps_test
             d3d8_ps_test d3d8_cs_test d3d8_modes_test camera_aspect_test hud_aspect_test input_ui_test rumble_test)
  add_test(NAME ${test} COMMAND ${test})
endforeach()
add_test(NAME wfile_test COMMAND wfile_test "${CMAKE_CURRENT_BINARY_DIR}/wfile-data")
add_test(NAME wfile_no_cache_test COMMAND wfile_test "${CMAKE_CURRENT_BINARY_DIR}/wfile-no-cache-data")
add_test(NAME bink_test COMMAND bink_test "${CMAKE_CURRENT_BINARY_DIR}/bink-data")
add_test(NAME config_test COMMAND config_test "${CMAKE_CURRENT_BINARY_DIR}/config-data")
set_tests_properties(wfile_no_cache_test PROPERTIES ENVIRONMENT "SNX_FILE_CACHE_MB=0")
set_tests_properties(rep_test fist_test crand_test qsort_test perf_ovr_test vmem_test heap_test clock_scale_test
                     nxfps_test d3d8_ps_test d3d8_cs_test d3d8_modes_test camera_aspect_test hud_aspect_test
                     input_ui_test rumble_test wfile_test wfile_no_cache_test bink_test config_test
                     PROPERTIES TIMEOUT 60)
