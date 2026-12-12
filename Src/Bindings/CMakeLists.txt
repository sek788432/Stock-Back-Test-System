add_library(
  bte_result_replay_bindings
  STATIC
    Include/Bte/Bindings/ResultCatalogSnapshot.h
    Include/Bte/Bindings/ResultReplay.h
    Include/Bte/Bindings/ResultLibraryRequests.h
    Include/Bte/Bindings/ResultReplayRequests.h
    Replay/ResultCatalogSnapshot.cpp
    Replay/ResultReplay.cpp
    Replay/ResultReplayTestHooks.h
    Replay/ResultLibraryRequests.cpp
    Replay/ResultLibraryRequestsTestHooks.h
    Replay/ResultReplayRequests.cpp
    Replay/ResultReplayRequestsTestHooks.h)

add_library(bte::result_replay_bindings ALIAS bte_result_replay_bindings)

target_include_directories(
  bte_result_replay_bindings
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/Include"
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Replay")

target_link_libraries(
  bte_result_replay_bindings
  PUBLIC
    bte::core
    bte::results
    Qt6::Core
  PRIVATE
    bte::data
    Qt6::Concurrent)

target_compile_features(bte_result_replay_bindings PUBLIC cxx_std_20)

add_library(
  bte_bindings
  STATIC
    Include/Bte/Bindings/BacktestSessionVm.h
    Include/Bte/Bindings/ManualTradingStart.h
    Include/Bte/Bindings/ManualTradingIndicators.h
    Include/Bte/Bindings/ReplayDataLoader.h
    Include/Bte/Bindings/ReplaySessionVm.h
    Include/Bte/Bindings/ReplayPreviewRequests.h
    Backtest/BacktestSessionVm.cpp
    Backtest/ManualTradingStart.cpp
    Backtest/ManualTradingIndicators.cpp
    Backtest/BacktestSessionVmTestHooks.h
    Replay/ReplayDataLoader.cpp
    Replay/ReplayDataLoaderTestHooks.h
    Replay/ReplayPreviewRequests.cpp
    Replay/ReplayPreviewRequestsTestHooks.h
    Replay/ReplaySessionVm.cpp)

add_library(bte::bindings ALIAS bte_bindings)

target_include_directories(
  bte_bindings
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/Include"
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Backtest"
    "${CMAKE_CURRENT_SOURCE_DIR}/Replay")

target_link_libraries(
  bte_bindings
  PUBLIC
    bte::core
    bte::result_replay_bindings
    bte::results
    bte::python_strategy
    bte::indicators
    bte::strategy
    Qt6::Core
  PRIVATE
    bte::data
    bte::engine
    Qt6::Concurrent)

target_compile_definitions(
  bte_bindings
  PRIVATE
    BTE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    BTE_PROJECT_VERSION="${PROJECT_VERSION}")

target_compile_features(bte_bindings PUBLIC cxx_std_20)

if(BTE_BUILD_TESTS)
  target_compile_definitions(
    bte_result_replay_bindings PRIVATE BTE_ENABLE_TEST_HOOKS)
  target_compile_definitions(bte_bindings PRIVATE BTE_ENABLE_TEST_HOOKS)
endif()
