add_executable(
  bte_core_tests
  Unit/Core/UnitTest_Bar.cpp
  Unit/Core/UnitTest_CanonicalJson.cpp
  Unit/Core/UnitTest_Cancellation.cpp
  Unit/Core/UnitTest_Path.cpp
  Unit/Core/UnitTest_Result.cpp
  Unit/Core/UnitTest_Time.cpp)

target_link_libraries(
  bte_core_tests
  PRIVATE
    bte::core
    GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(bte_core_tests DISCOVERY_TIMEOUT 30)

add_executable(
  bte_data_tests
  Unit/Data/UnitTest_CsvBarStream.cpp
  Unit/Data/UnitTest_ReleaseSnapshot.cpp)

target_link_libraries(
  bte_data_tests
  PRIVATE
    bte::data
    GTest::gtest_main
    SQLite::SQLite3)

target_compile_definitions(
  bte_data_tests
  PRIVATE
    BTE_ENABLE_TEST_HOOKS
    BTE_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures")

target_include_directories(
  bte_data_tests
  PRIVATE
    "${PROJECT_SOURCE_DIR}/Src/Backend/Data/Private")

gtest_discover_tests(bte_data_tests DISCOVERY_TIMEOUT 30)

add_executable(
  bte_results_tests
  Unit/Results/UnitTest_ResultStore.cpp
  Unit/Results/UnitTest_TradingResultCodec.cpp)

target_link_libraries(
  bte_results_tests
  PRIVATE
    bte::results
    bte::data
    GTest::gtest_main
    SQLite::SQLite3)

target_include_directories(
  bte_results_tests
  PRIVATE
    "${PROJECT_SOURCE_DIR}/Src/Backend/Results/Private"
    "${PROJECT_SOURCE_DIR}/Src/Backend/Data/Private")

gtest_discover_tests(bte_results_tests DISCOVERY_TIMEOUT 30)

add_executable(
  bte_indicators_tests
  Unit/Indicators/UnitTest_StreamingIndicator.cpp)

target_link_libraries(
  bte_indicators_tests
  PRIVATE
    bte::indicators
    GTest::gtest_main)

target_compile_definitions(
  bte_indicators_tests
  PRIVATE BTE_INDICATOR_FIXTURE_DIR="${CMAKE_CURRENT_BINARY_DIR}/IndicatorReference")

gtest_discover_tests(bte_indicators_tests DISCOVERY_TIMEOUT 30)

add_executable(
  bte_strategy_tests
  Unit/Strategy/UnitTest_SelectableStrategy.cpp)

target_link_libraries(
  bte_strategy_tests
  PRIVATE
    bte::strategy
    GTest::gtest_main)

target_include_directories(
  bte_strategy_tests
  PRIVATE
    "${PROJECT_SOURCE_DIR}/Src/Backend/Strategy/Private")

gtest_discover_tests(bte_strategy_tests DISCOVERY_TIMEOUT 30)

add_executable(
  bte_engine_tests
  Unit/Engine/UnitTest_Backtest.cpp
  Unit/Engine/UnitTest_StrategyAdapter.cpp
  Unit/Engine/UnitTest_RecordedBacktest.cpp
  Unit/Engine/UnitTest_Replay.cpp)

target_link_libraries(
  bte_engine_tests
  PRIVATE
    bte::engine
    GTest::gtest_main)

target_include_directories(
  bte_engine_tests
  PRIVATE
    "${PROJECT_SOURCE_DIR}/Src/Backend/Results/Private"
    "${PROJECT_SOURCE_DIR}/Src/Backend/Engine/Private")

gtest_discover_tests(bte_engine_tests DISCOVERY_TIMEOUT 30)

if(BTE_BUILD_QT_APP)
  add_executable(
    bte_trading_tests
    Unit/Bindings/UnitTest_TradingIndicators.cpp)

  target_link_libraries(
    bte_trading_tests
    PRIVATE
      bte::bindings
      GTest::gtest_main)

  target_include_directories(
    bte_trading_tests
    BEFORE
    PRIVATE
      "${googletest_SOURCE_DIR}/googletest/include")

  gtest_discover_tests(bte_trading_tests DISCOVERY_TIMEOUT 30)
endif()

add_executable(
  bte_python_strategy_tests
  Unit/Bindings/UnitTest_ManagedWorkerProcess.cpp
  Unit/Bindings/UnitTest_PythonWorkerBootstrap.cpp
  Unit/Bindings/UnitTest_PythonWorkerStrategy.cpp
  Unit/Bindings/UnitTest_RuntimeProfile.cpp
  Unit/Bindings/UnitTest_StrategyProtocol.cpp)

target_link_libraries(
  bte_python_strategy_tests
  PRIVATE
    bte::engine
    bte::python_strategy
    GTest::gtest_main)

if(BTE_BUILD_QT_APP)
  target_link_libraries(
    bte_python_strategy_tests
    PRIVATE
      bte::result_replay_bindings)
  target_compile_definitions(
    bte_python_strategy_tests
    PRIVATE
      BTE_TEST_PYTHON_RESULT_REPLAY)
endif()

target_link_libraries(bte_python_strategy_tests PRIVATE bte::results)

target_include_directories(
  bte_python_strategy_tests
  BEFORE
  PRIVATE
    "${googletest_SOURCE_DIR}/googletest/include")

target_include_directories(
  bte_python_strategy_tests
  PRIVATE
    "${PROJECT_SOURCE_DIR}/Src/Bindings/Python")

gtest_discover_tests(bte_python_strategy_tests DISCOVERY_TIMEOUT 30)

add_executable(bte_python_worker_fixture Unit/Bindings/StrategyWorkerFixture.cpp)

target_link_libraries(
  bte_python_worker_fixture
  PRIVATE
    bte::python_strategy)

target_include_directories(
  bte_python_worker_fixture
  PRIVATE
    "${PROJECT_SOURCE_DIR}/Src/Bindings/Python")

target_compile_features(bte_python_worker_fixture PRIVATE cxx_std_20)

target_compile_definitions(
  bte_python_strategy_tests
  PRIVATE
    BTE_WORKER_FIXTURE_PATH="$<TARGET_FILE:bte_python_worker_fixture>")

add_dependencies(bte_python_strategy_tests bte_python_worker_fixture)
target_compile_features(bte_python_strategy_tests PRIVATE cxx_std_20)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
cmake_path(CONVERT "${Python3_EXECUTABLE}" TO_CMAKE_PATH_LIST
           bte_test_python_executable NORMALIZE)

add_custom_command(
  OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/IndicatorReference/Bars.csv"
         "${CMAKE_CURRENT_BINARY_DIR}/IndicatorReference/Expected.csv"
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Indicators/GenerateReference.py"
          "${CMAKE_CURRENT_BINARY_DIR}/IndicatorReference"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Indicators/GenerateReference.py"
  VERBATIM)
add_custom_target(
  bte_indicator_reference
  DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/IndicatorReference/Bars.csv"
          "${CMAKE_CURRENT_BINARY_DIR}/IndicatorReference/Expected.csv")
add_dependencies(bte_indicators_tests bte_indicator_reference)

target_compile_definitions(
  bte_python_strategy_tests
  PRIVATE
    BTE_ENABLE_TEST_HOOKS
    BTE_TEST_PYTHON_EXECUTABLE="${bte_test_python_executable}"
    BTE_PYTHON_WORKER_BOOTSTRAP_PATH="${PROJECT_SOURCE_DIR}/Src/Bindings/Python/worker_bootstrap.py")

if(BTE_BUNDLE_MANAGED_PYTHON_RUNTIME)
  target_compile_definitions(
    bte_python_strategy_tests
    PRIVATE
      BTE_TEST_MANAGED_RUNTIME_PROFILE_PATH="${BTE_PYTHON_RUNTIME_PROFILE_OUTPUT_DIR}")
  add_dependencies(
    bte_python_strategy_tests
    bte_python_runtime_profile)
endif()

add_test(
  NAME bte_project_standards_tests
  COMMAND
    ${Python3_EXECUTABLE} -m unittest discover
    -v
    -s ${CMAKE_CURRENT_SOURCE_DIR}/Unit/Tools
    -p UnitTest_*.py)
set_tests_properties(
  bte_project_standards_tests
  PROPERTIES ENVIRONMENT
    "PYTHONDONTWRITEBYTECODE=1;BTE_SNAPSHOT_BUILDER=$<TARGET_FILE:bte_snapshot_builder>;BTE_TEST_CMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}")

if(BTE_BUILD_QT_APP)
  add_executable(
    bte_frontend_viewport_tests
    Unit/Frontend/UnitTest_ReplayBarViewport.cpp)

  set_target_properties(bte_frontend_viewport_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_frontend_viewport_tests
    PRIVATE bte::frontend Qt6::Test Qt6::Widgets)

  add_test(
    NAME bte_frontend_viewport_tests
    COMMAND bte_frontend_viewport_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_frontend_viewport_tests.log,txt")

  add_executable(
    bte_frontend_tests
    Unit/Frontend/UnitTest_ReplayTab.cpp)

  set_target_properties(bte_frontend_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_frontend_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)

  target_include_directories(
    bte_frontend_tests PRIVATE "${PROJECT_SOURCE_DIR}/Src/Bindings/Replay")

  add_test(
    NAME bte_frontend_tests
    COMMAND bte_frontend_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_frontend_tests.log,txt")
  set_tests_properties(
    bte_frontend_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(
    bte_result_replay_frontend_tests
    Unit/Frontend/UnitTest_ResultReplayTab.cpp)

  set_target_properties(
    bte_result_replay_frontend_tests
    PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_result_replay_frontend_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)

  target_include_directories(
    bte_result_replay_frontend_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Frontend/Replay"
      "${PROJECT_SOURCE_DIR}/Src/Bindings/Replay")

  add_test(
    NAME bte_result_replay_frontend_tests
    COMMAND bte_result_replay_frontend_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_result_replay_frontend_tests.log,txt")
  set_tests_properties(
    bte_result_replay_frontend_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  if(WIN32)
    # The clustered-fill replay performs substantial native Windows file I/O.
    set_tests_properties(bte_result_replay_frontend_tests PROPERTIES TIMEOUT 1200)
    set_property(TEST bte_result_replay_frontend_tests APPEND PROPERTY
      ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=600000")
  endif()

  add_executable(
    bte_backtest_frontend_tests
    Unit/Frontend/UnitTest_BacktestTab.cpp)

  set_target_properties(bte_backtest_frontend_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_backtest_frontend_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)

  target_include_directories(
    bte_backtest_frontend_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Frontend/Backtest")

  if(BTE_BUNDLE_MANAGED_PYTHON_RUNTIME)
    target_compile_definitions(
      bte_backtest_frontend_tests
      PRIVATE
        BTE_TEST_MANAGED_RUNTIME_PROFILE_PATH="${BTE_PYTHON_RUNTIME_PROFILE_OUTPUT_DIR}"
        BTE_PYTHON_WORKER_BOOTSTRAP_PATH="${PROJECT_SOURCE_DIR}/Src/Bindings/Python/worker_bootstrap.py")
    add_dependencies(
      bte_backtest_frontend_tests
      bte_python_runtime_profile)
  endif()

  add_test(
    NAME bte_backtest_frontend_tests
    COMMAND bte_backtest_frontend_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_backtest_frontend_tests.log,txt")
  set_tests_properties(
    bte_backtest_frontend_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(
    bte_strategy_frontend_tests
    Unit/Frontend/UnitTest_StrategyTab.cpp)

  set_target_properties(bte_strategy_frontend_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_strategy_frontend_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)

  target_include_directories(
    bte_strategy_frontend_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Bindings/Python")

  target_compile_definitions(
    bte_strategy_frontend_tests
    PRIVATE
      BTE_ENABLE_TEST_HOOKS
      BTE_TEST_PYTHON_EXECUTABLE="${bte_test_python_executable}"
      BTE_PYTHON_WORKER_BOOTSTRAP_PATH="${PROJECT_SOURCE_DIR}/Src/Bindings/Python/worker_bootstrap.py")

  add_test(
    NAME bte_strategy_frontend_tests
    COMMAND bte_strategy_frontend_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/StrategyTest.log,txt")
  set_tests_properties(
    bte_strategy_frontend_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(
    bte_python_source_editor_tests
    Unit/Frontend/UnitTest_PythonSourceEditor.cpp
    ${PROJECT_SOURCE_DIR}/Src/Frontend/Strategies/PythonSourceEditor.cpp)

  set_target_properties(bte_python_source_editor_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_python_source_editor_tests
    PRIVATE
      Qt6::Test
      Qt6::Widgets)

  target_include_directories(
    bte_python_source_editor_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Frontend/Strategies")

  add_test(
    NAME bte_python_source_editor_tests
    COMMAND bte_python_source_editor_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_python_source_editor_tests.log,txt")
  set_tests_properties(
    bte_python_source_editor_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(
    bte_app_shell_tests
    Unit/Frontend/UnitTest_MainWindow.cpp
    ${CMAKE_SOURCE_DIR}/Src/App/MainWindow.cpp
    ${CMAKE_SOURCE_DIR}/Src/App/MarketUpdateController.cpp
    ${CMAKE_SOURCE_DIR}/Src/App/MarketUpdateController.h)

  set_target_properties(bte_app_shell_tests PROPERTIES AUTOMOC ON)
  target_compile_definitions(bte_app_shell_tests PRIVATE BTE_TEST_PYTHON_EXECUTABLE="${bte_test_python_executable}")

  target_include_directories(
    bte_app_shell_tests
    PRIVATE
      ${CMAKE_SOURCE_DIR}/Src/App
      ${CMAKE_SOURCE_DIR}/Src/Backend/Results/Private)

  target_link_libraries(
    bte_app_shell_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)

  add_test(
    NAME bte_app_shell_tests
    COMMAND bte_app_shell_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_app_shell_tests.log,txt")
  set_tests_properties(
    bte_app_shell_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(
    bte_result_library_requests_tests
    Unit/Frontend/UnitTest_ResultLibraryRequests.cpp)
  set_target_properties(bte_result_library_requests_tests PROPERTIES AUTOMOC ON)
  target_link_libraries(
    bte_result_library_requests_tests
    PRIVATE
      bte::bindings
      Qt6::Test
      Qt6::Widgets)
  target_include_directories(
    bte_result_library_requests_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Bindings/Replay")
  add_test(
    NAME bte_result_library_requests_tests
    COMMAND bte_result_library_requests_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_result_library_requests_tests.log,txt")

  add_executable(
    bte_results_frontend_tests
    Unit/Frontend/UnitTest_ResultsTab.cpp)
  set_target_properties(bte_results_frontend_tests PROPERTIES AUTOMOC ON)
  target_link_libraries(
    bte_results_frontend_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)
  target_include_directories(
    bte_results_frontend_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Bindings/Replay"
      "${PROJECT_SOURCE_DIR}/Src/Frontend/Results")
  add_test(
    NAME bte_results_frontend_tests
    COMMAND bte_results_frontend_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_results_frontend_tests.log,txt")

  add_test(
    NAME bte_app_startup_smoke
    COMMAND stockBacktester --smoke-test -platform offscreen)
  set_tests_properties(
    bte_app_startup_smoke
    PROPERTIES
      TIMEOUT 30
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  if(BTE_BUNDLE_MANAGED_PYTHON_RUNTIME)
    add_test(
      NAME bte_python_app_bundle_runtime
      COMMAND
        "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/Tools/BuildPythonRuntime.py"
        --verify-app-bundle
        "$<TARGET_BUNDLE_DIR:stockBacktester>")
    set_tests_properties(
      bte_python_app_bundle_runtime
      PROPERTIES
        TIMEOUT 120
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
  endif()

  add_executable(
    bte_frontend_chart_tests
    Unit/Frontend/UnitTest_QtChartsCandlestickView.cpp)

  set_target_properties(bte_frontend_chart_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_frontend_chart_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)

  add_test(
    NAME bte_frontend_chart_tests
    COMMAND bte_frontend_chart_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_frontend_chart_tests.log,txt")
  set_tests_properties(
    bte_frontend_chart_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(
    bte_frontend_vm_tests
    Unit/Frontend/UnitTest_ReplaySessionVm.cpp)

  set_target_properties(bte_frontend_vm_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_frontend_vm_tests
    PRIVATE
      bte::bindings
      Qt6::Test)

  add_test(
    NAME bte_frontend_vm_tests
    COMMAND bte_frontend_vm_tests -o -,txt
      -o "${CMAKE_CURRENT_BINARY_DIR}/bte_frontend_vm_tests.log,txt")
  set_tests_properties(
    bte_frontend_vm_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(
    bte_result_replay_tests
    Unit/Bindings/UnitTest_ResultReplay.cpp)

  target_link_libraries(
    bte_result_replay_tests
    PRIVATE
      GTest::gtest_main
      bte::bindings)

  target_include_directories(
    bte_result_replay_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Backend/Results/Private"
      "${PROJECT_SOURCE_DIR}/Src/Backend/Engine/Private"
      "${PROJECT_SOURCE_DIR}/Src/Bindings/Replay")

  gtest_discover_tests(bte_result_replay_tests DISCOVERY_TIMEOUT 30)

  add_executable(
    bte_replay_fixture_tests
    Unit/Replay/UnitTest_ReplayFixture.cpp)

  target_compile_definitions(
    bte_replay_fixture_tests
    PRIVATE
      BTE_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

  target_link_libraries(
    bte_replay_fixture_tests
    PRIVATE
      GTest::gtest_main
      bte::result_replay_bindings
      bte::results
      bte::data
      Qt6::Core)

  get_target_property(
    replay_fixture_dependencies
    bte_replay_fixture_tests
    LINK_LIBRARIES)
  get_target_property(
    result_replay_dependencies
    bte_result_replay_bindings
    LINK_LIBRARIES)
  foreach(
    forbidden_replay_dependency
    IN ITEMS bte::bindings bte::engine bte::strategy)
    if(
      forbidden_replay_dependency IN_LIST replay_fixture_dependencies
      OR forbidden_replay_dependency IN_LIST result_replay_dependencies)
      message(
        FATAL_ERROR
        "Replay fixture path must not link ${forbidden_replay_dependency}")
    endif()
  endforeach()

  gtest_discover_tests(bte_replay_fixture_tests DISCOVERY_TIMEOUT 30)

  add_executable(
    bte_replay_backtest_determinism_tests
    Unit/Replay/UnitTest_ReplayBacktestDeterminism.cpp)

  target_compile_definitions(
    bte_replay_backtest_determinism_tests
    PRIVATE
      BTE_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

  target_link_libraries(
    bte_replay_backtest_determinism_tests
    PRIVATE
      GTest::gtest_main
      bte::bindings
      bte::engine)

  gtest_discover_tests(
    bte_replay_backtest_determinism_tests
    DISCOVERY_TIMEOUT 30)

  add_executable(
    bte_canonical_exchange_tests
    Unit/Replay/UnitTest_CanonicalExchange.cpp)
  target_link_libraries(
    bte_canonical_exchange_tests
    PRIVATE
      GTest::gtest_main
      bte::result_replay_bindings
      bte::results
      Qt6::Core)
  add_test(
    NAME bte_canonical_exchange
    COMMAND
      "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/Tools/VerifyCanonicalExchange.py"
      --producer "$<TARGET_FILE:bte_replay_backtest_determinism_tests>"
      --consumer "$<TARGET_FILE:bte_canonical_exchange_tests>")
  set_tests_properties(bte_canonical_exchange PROPERTIES TIMEOUT 130)

  add_executable(
    bte_backtest_vm_tests
    Unit/Frontend/UnitTest_BacktestSessionVm.cpp)

  set_target_properties(bte_backtest_vm_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_backtest_vm_tests
    PRIVATE
      bte::bindings
      bte::engine
      bte::python_strategy
      Qt6::Test)

  target_include_directories(
    bte_backtest_vm_tests
    PRIVATE
      "${CMAKE_SOURCE_DIR}/Src/Bindings/Backtest"
      "${CMAKE_SOURCE_DIR}/Src/Backend/Data/Private")

  if(BTE_BUNDLE_MANAGED_PYTHON_RUNTIME)
    target_compile_definitions(
      bte_backtest_vm_tests
      PRIVATE
        BTE_TEST_MANAGED_RUNTIME_PROFILE_PATH="${BTE_PYTHON_RUNTIME_PROFILE_OUTPUT_DIR}"
        BTE_PYTHON_WORKER_BOOTSTRAP_PATH="${PROJECT_SOURCE_DIR}/Src/Bindings/Python/worker_bootstrap.py")
    add_dependencies(
      bte_backtest_vm_tests
      bte_python_runtime_profile)
  endif()

  add_executable(
    bte_trading_start_tests
    Unit/Bindings/UnitTest_TradingStart.cpp)

  target_link_libraries(
    bte_trading_start_tests
    PRIVATE
      bte::bindings
      GTest::gtest_main)

  target_include_directories(
    bte_trading_start_tests
    BEFORE
    PRIVATE
      "${googletest_SOURCE_DIR}/googletest/include"
      "${PROJECT_SOURCE_DIR}/Src/Backend/Results/Private")

  gtest_discover_tests(bte_trading_start_tests DISCOVERY_TIMEOUT 30)

  add_test(
    NAME bte_backtest_vm_tests
    COMMAND bte_backtest_vm_tests -o -,txt
      -o "${CMAKE_CURRENT_BINARY_DIR}/bte_backtest_vm_tests.log,txt")
  set_tests_properties(
    bte_backtest_vm_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  if(BTE_BUNDLE_MANAGED_PYTHON_RUNTIME)
    set_property(
      TEST bte_backtest_vm_tests
      APPEND PROPERTY ENVIRONMENT
        "QTEST_FUNCTION_TIMEOUT=600000")
  endif()

  add_executable(
    bte_frontend_data_loader_tests
    Unit/Frontend/UnitTest_ReplayDataLoader.cpp)

  set_target_properties(bte_frontend_data_loader_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_frontend_data_loader_tests
    PRIVATE
      bte::bindings
      Qt6::Test)
  target_include_directories(
    bte_frontend_data_loader_tests
    PRIVATE "${PROJECT_SOURCE_DIR}/Src/Bindings/Replay")

  add_test(
    NAME bte_frontend_data_loader_tests
    COMMAND bte_frontend_data_loader_tests -o -,txt
      -o "${CMAKE_CURRENT_BINARY_DIR}/bte_frontend_data_loader_tests.log,txt")

  add_executable(
    bte_market_monitor_frontend_tests
    Unit/Frontend/UnitTest_MarketMonitorTab.cpp)

  set_target_properties(bte_market_monitor_frontend_tests PROPERTIES AUTOMOC ON)

  target_link_libraries(
    bte_market_monitor_frontend_tests
    PRIVATE
      bte::frontend
      Qt6::Test
      Qt6::Widgets)

  target_include_directories(
    bte_market_monitor_frontend_tests
    PRIVATE
      "${PROJECT_SOURCE_DIR}/Src/Frontend/MarketMonitor")

  target_compile_definitions(
    bte_market_monitor_frontend_tests
    PRIVATE
      BTE_TEST_PYTHON_EXECUTABLE="${bte_test_python_executable}")

  add_test(
    NAME bte_market_monitor_frontend_tests
    COMMAND bte_market_monitor_frontend_tests -platform offscreen
      -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/bte_market_monitor_frontend_tests.log,txt")
  set_tests_properties(
    bte_market_monitor_frontend_tests
    PROPERTIES
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
endif()

add_executable(bte_result_process_helper Unit/Results/ResultProcessHelper.cpp)
target_link_libraries(bte_result_process_helper PRIVATE bte::results)
target_include_directories(
  bte_result_process_helper
  PRIVATE "${PROJECT_SOURCE_DIR}/Src/Backend/Results/Private")
target_compile_definitions(
  bte_result_process_helper PRIVATE BTE_ENABLE_TEST_HOOKS)
add_test(
  NAME bte_result_process_tests
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/Tools/TestResultProcesses.py"
          "$<TARGET_FILE:bte_result_process_helper>")
set_tests_properties(bte_result_process_tests PROPERTIES TIMEOUT 60)
