add_executable(lb_tests
    test_orderbook.cpp
    test_allocator.cpp
    test_ring_buffer.cpp
    test_alpha_signals.cpp
    test_backtest_harness.cpp
    test_feed_handler.cpp
    test_synthetic_generator.cpp
    test_oms.cpp
    test_latency.cpp
)
target_link_libraries(lb_tests PRIVATE latencybook_core gtest_main lb_warnings lb_sanitizers lb_config)
target_include_directories(lb_tests PRIVATE ${CMAKE_SOURCE_DIR}/include)

include(GoogleTest)
gtest_discover_tests(lb_tests)
