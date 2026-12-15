cmake_minimum_required(VERSION 3.25)
project(TitanMonitor VERSION 0.2.0 LANGUAGES C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Titan Monitor requires a 64-bit toolchain")
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 17)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin" CACHE PATH "Runtime output directory")
set(TITAN_VERSION "0.2.0" CACHE STRING "Titan Monitor release version")

# Each desktop uses its native window backend and operating-system collectors.
if(NOT WIN32)
    include(CTest)
    add_subdirectory(StorageEngine)
    add_subdirectory(Platform/Linux)
    return()
endif()

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
                        _WIN32_WINNT=0x0A00 WINVER=0x0A00)
if(MINGW)
    add_link_options(-static -static-libgcc -static-libstdc++)
endif()

add_library(titan_trace STATIC Collector/ETW/Decode.cpp Collector/ETW/Trace.cpp
    Collector/ETW/HardwareSources.cpp Collector/LiveFeed.cpp)
target_include_directories(titan_trace PUBLIC "${PROJECT_SOURCE_DIR}")
target_link_libraries(titan_trace PUBLIC advapi32 ole32 tdh ws2_32)

function(titan_unicode target)
    if(MINGW)
        target_link_options(${target} PRIVATE -municode)
    endif()
endfunction()

include(CTest)
add_library(titan_correlation STATIC CorrelationEngine/Scheduling.cpp CorrelationEngine/ModuleTracker.cpp
    CorrelationEngine/DriverProfiler.cpp)
target_link_libraries(titan_correlation PUBLIC titan_trace)
add_library(titan_symbols STATIC Collector/SymbolEngine/Symbols.cpp)
target_include_directories(titan_symbols PUBLIC "${PROJECT_SOURCE_DIR}")
target_link_libraries(titan_symbols PUBLIC dbghelp)
add_library(titan_capture_main OBJECT Tools/Capture.cpp)
add_subdirectory(StorageEngine)
target_link_libraries(titan_capture_main PRIVATE titan_correlation titan_storage titan_symbols)
foreach(tool TitanCLI TitanCollector)
    add_executable(${tool} $<TARGET_OBJECTS:titan_capture_main>)
    target_link_libraries(${tool} PRIVATE titan_correlation titan_storage titan_symbols)
    titan_unicode(${tool})
endforeach()
add_executable(TitanService Service/Main.cpp Service/LivePipe.cpp Service/PacketBroker.cpp)
target_link_libraries(TitanService PRIVATE titan_correlation wtsapi32)
titan_unicode(TitanService)
add_executable(TitanDriverSetup Installer/DriverSetup.cpp)
target_link_libraries(TitanDriverSetup PRIVATE advapi32 setupapi crypt32)
titan_unicode(TitanDriverSetup)
add_executable(TitanBenchmark Benchmarks/Workload.cpp)
add_executable(TitanDriverWorkload Benchmarks/DriverWorkload.cpp)
target_include_directories(TitanBenchmark PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(TitanBenchmark PRIVATE advapi32)
titan_unicode(TitanBenchmark)
if(BUILD_TESTING)
    add_executable(TitanCoreTests Tests/Core.cpp)
    target_link_libraries(TitanCoreTests PRIVATE titan_correlation)
    add_test(NAME core COMMAND TitanCoreTests)
    add_executable(TitanDriverProfilerTests Tests/DriverProfiler.cpp)
    target_link_libraries(TitanDriverProfilerTests PRIVATE titan_correlation)
    add_test(NAME driver-profiler COMMAND TitanDriverProfilerTests)
    add_executable(TitanSymbolTests Tests/Symbols.cpp)
    target_link_libraries(TitanSymbolTests PRIVATE titan_symbols)
    add_test(NAME symbols COMMAND TitanSymbolTests)
    add_executable(TitanDriverProtocolTests Driver/Tests/Protocol.c)
    target_include_directories(TitanDriverProtocolTests PRIVATE "${PROJECT_SOURCE_DIR}/Shared")
    add_test(NAME driver-protocol COMMAND TitanDriverProtocolTests --abi)
    add_test(NAME etl-replay COMMAND TitanCLI --input
        "${PROJECT_SOURCE_DIR}/Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl")
    set_tests_properties(etl-replay PROPERTIES PASS_REGULAR_EXPRESSION "events=19 selected=19 malformed=0 clock=1")
    add_executable(TitanArchiveCrashTest Tests/ArchiveCrash.cpp)
    target_link_libraries(TitanArchiveCrashTest PRIVATE titan_storage)
    titan_unicode(TitanArchiveCrashTest)
    add_test(NAME archive-roundtrip COMMAND "${CMAKE_COMMAND}"
        "-DCLI=$<TARGET_FILE:TitanCLI>"
        "-DCRASH=$<TARGET_FILE:TitanArchiveCrashTest>"
        "-DSAMPLE=${PROJECT_SOURCE_DIR}/Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${PROJECT_SOURCE_DIR}/Tests/Archive.cmake")
endif()
install(TARGETS TitanCLI TitanCollector TitanService TitanBenchmark TitanDriverSetup TitanDriverWorkload
    RUNTIME DESTINATION bin)
if(BUILD_TESTING)
    install(TARGETS TitanDriverProtocolTests RUNTIME DESTINATION bin)
    install(TARGETS TitanCoreTests TitanSymbolTests TitanDriverProfilerTests TitanArchiveCrashTest
        RUNTIME DESTINATION Validation)
endif()
install(FILES SDK/TitanInstrumentation.hpp Shared/TitanDriver.h Shared/TitanPacket.h DESTINATION include/titan)
install(FILES Shared/InstrumentationProvider.hpp DESTINATION include/titan/Shared)
install(DIRECTORY Documentation/Samples DESTINATION Documentation)
install(DIRECTORY Installer/ DESTINATION Installer FILES_MATCHING PATTERN "*.ps1" PATTERN "*.sh")
install(FILES Installer/README.md DESTINATION Installer)
install(FILES Benchmarks/DriverReplay.ps1 DESTINATION Benchmarks)
install(FILES README.md RESEARCH.md ARCHITECTURE.md ROADMAP.md PROGRESS.md CAPABILITIES.md DRIVER_DESIGN.md
    SECURITY.md EVENT_PROTOCOL.md PERFORMANCE.md LIMITATIONS.md TEST_REPORT.md BUILD.md
    Documentation/DriverProfiling.md Documentation/DriverCapabilityMatrix.md
    DESTINATION Documentation)
option(TITAN_BUILD_DASHBOARD "Build the ImGui/Direct3D dashboard" ON)
if(TITAN_BUILD_DASHBOARD)
    add_subdirectory(Dashboard)
endif()

