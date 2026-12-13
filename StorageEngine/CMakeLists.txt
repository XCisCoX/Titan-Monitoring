include(FetchContent)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(titan_zstd
    URL https://codeload.github.com/facebook/zstd/zip/refs/tags/v1.5.7
    URL_HASH SHA256=7897bc5d620580d9b7cd3539c44b59d78f3657d33663fe97a145e07b4ebd69a4
    SOURCE_SUBDIR build/cmake)
FetchContent_MakeAvailable(titan_zstd)
add_library(titan_storage STATIC Archive.cpp)
if(WIN32)
    target_link_libraries(titan_storage PUBLIC titan_trace PRIVATE libzstd_static)
else()
    target_include_directories(titan_storage PUBLIC "${PROJECT_SOURCE_DIR}")
    target_link_libraries(titan_storage PRIVATE libzstd_static ${CMAKE_DL_LIBS})
endif()
install(FILES "${titan_zstd_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME Zstandard.txt)

