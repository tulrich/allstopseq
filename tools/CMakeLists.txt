add_executable(fmfit fmfit/fmfit_main.cc)
target_link_libraries(fmfit PRIVATE eeq_dsp)

add_executable(render render/render_main.cc)
target_link_libraries(render PRIVATE eeq_model)

add_executable(bench bench/bench_main.cc)
target_link_libraries(bench PRIVATE eeq_model)
