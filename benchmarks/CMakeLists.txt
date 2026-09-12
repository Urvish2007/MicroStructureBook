# Each benchmark is its own executable (matching how you'd typically run
# one focused benchmark at a time), all wired to the fetched Google
# Benchmark target. run_benchmarks.sh (in scripts/) runs all of them and
# consolidates the output into one results file.
foreach(bench_name IN ITEMS
    bench_allocator
    bench_ring_buffer
    bench_orderbook
    bench_context_switch
    bench_page_fault
    bench_io_blocking
)
    add_executable(${bench_name} ${bench_name}.cpp)
    target_link_libraries(${bench_name} PRIVATE latencybook_core benchmark::benchmark
                                                 lb_warnings lb_sanitizers lb_config)
    target_include_directories(${bench_name} PRIVATE ${CMAKE_SOURCE_DIR}/include)
endforeach()
