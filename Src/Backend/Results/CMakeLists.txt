add_library(
  bte_results
  STATIC
    Include/Bte/Results/ResultStore.h
    Include/Bte/Results/ReproducibilityCoordinator.h
    Include/Bte/Results/ReproducibilityStore.h
    Private/ResultStore.cpp
    Private/ManualTradingResultCodec.cpp
    Private/ManualTradingResultCodec.h
    Private/ResultProvenanceCodec.cpp
    Private/ResultProvenanceCodec.h
    Private/ResultCatalogSummaryIndex.cpp
    Private/ResultCatalogSummaryIndex.h
    Private/ReproducibilityCoordinator.cpp
    Private/ReproducibilityStore.cpp
    Private/ResultStoreTestHooks.h
    Private/ReproducibilityStoreTestHooks.h)

add_library(bte::results ALIAS bte_results)

target_include_directories(
  bte_results
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/Include"
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Private")

target_link_libraries(
  bte_results
  PUBLIC
    bte::core
    bte::data
  PRIVATE
    SQLite::SQLite3)

target_compile_features(bte_results PUBLIC cxx_std_20)

if(BTE_BUILD_TESTS)
  target_compile_definitions(bte_results PRIVATE BTE_ENABLE_TEST_HOOKS)
endif()
