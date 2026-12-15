find_package(Threads REQUIRED)
find_package(SDL2 REQUIRED CONFIG)
find_package(SDL2_image REQUIRED CONFIG)
include(FetchContent)
FetchContent_Declare(titan_imgui
    URL https://codeload.github.com/ocornut/imgui/zip/4806a1924ff6181180bf5e4b8b79ab4394118875
    URL_HASH SHA256=a4b4845ed6736328083c896c5057ef51219455ceb6f908338adee0c84524805a)
FetchContent_Declare(titan_implot
    URL https://codeload.github.com/epezent/implot/zip/4707b245fbcd69075b1a8a74fa8d2435561b3134
    URL_HASH SHA256=3599a325d846b36e686ddb6573e809d98994b29eb703d895620e7efafa10ad44)
FetchContent_MakeAvailable(titan_imgui titan_implot)
add_library(titan_linux_gui STATIC
    "${titan_imgui_SOURCE_DIR}/imgui.cpp" "${titan_imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${titan_imgui_SOURCE_DIR}/imgui_tables.cpp" "${titan_imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${titan_imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp" "${titan_imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer2.cpp"
    "${titan_implot_SOURCE_DIR}/implot.cpp" "${titan_implot_SOURCE_DIR}/implot_items.cpp"
    "${PROJECT_SOURCE_DIR}/Dashboard/Theme.cpp")
target_include_directories(titan_linux_gui PUBLIC "${PROJECT_SOURCE_DIR}" "${titan_imgui_SOURCE_DIR}"
    "${titan_imgui_SOURCE_DIR}/backends" "${titan_implot_SOURCE_DIR}")
target_compile_definitions(titan_linux_gui PUBLIC ImDrawIdx=unsigned\ int)
target_link_libraries(titan_linux_gui PUBLIC SDL2::SDL2 SDL2_image::SDL2_image)

add_library(titan_linux_core STATIC Protocol.cpp Procfs.cpp Monitor.cpp "${PROJECT_SOURCE_DIR}/Dashboard/ReportData.cpp")
target_include_directories(titan_linux_core PUBLIC "${PROJECT_SOURCE_DIR}")
target_link_libraries(titan_linux_core PUBLIC titan_storage Threads::Threads)
target_compile_definitions(titan_linux_core PUBLIC TITAN_VERSION="${TITAN_VERSION}")
add_executable(TitanMonitorCLI TitanArchive.cpp)
target_link_libraries(TitanMonitorCLI PRIVATE titan_linux_core)
add_executable(TitanService Service.cpp)
target_link_libraries(TitanService PRIVATE titan_linux_core)
add_library(titan_linux_desktop OBJECT Desktop.cpp)
target_link_libraries(titan_linux_desktop PRIVATE titan_linux_core titan_linux_gui)
target_compile_definitions(titan_linux_desktop PRIVATE TITAN_LOGO_SOURCE="${PROJECT_SOURCE_DIR}/Dashboard/assets/titan-logo.png")
foreach(application TitanDashboard TitanReportViewer)
    add_executable(${application})
    target_link_libraries(${application} PRIVATE titan_linux_desktop)
endforeach()
if(BUILD_TESTING)
    add_executable(TitanLinuxTests "${PROJECT_SOURCE_DIR}/Tests/LinuxCore.cpp")
    target_link_libraries(TitanLinuxTests PRIVATE titan_linux_core)
    add_test(NAME linux-collector-recording COMMAND TitanLinuxTests)
    add_test(NAME linux-cli-version COMMAND TitanMonitorCLI --version)
    add_test(NAME linux-desktop-version COMMAND TitanDashboard --version)
    add_test(NAME linux-viewer-version COMMAND TitanReportViewer --version)
    add_test(NAME linux-service-version COMMAND TitanService --version)
    find_program(XVFB_RUN xvfb-run)
    if(XVFB_RUN)
        add_test(NAME linux-desktop-ui COMMAND "${XVFB_RUN}" -a "$<TARGET_FILE:TitanDashboard>" --smoke-ms 2400 --check-source)
        set_tests_properties(linux-desktop-ui PROPERTIES ENVIRONMENT "SDL_RENDER_DRIVER=software")
    endif()
endif()
install(TARGETS TitanMonitorCLI TitanDashboard TitanReportViewer RUNTIME DESTINATION bin)
install(PROGRAMS "$<TARGET_FILE:TitanService>" DESTINATION sbin RENAME titan-monitor-service)
install(FILES "${PROJECT_SOURCE_DIR}/Installer/Linux/titan-monitor.service" DESTINATION lib/systemd/system)
install(FILES "${PROJECT_SOURCE_DIR}/Installer/Linux/titan-monitor.desktop" "${PROJECT_SOURCE_DIR}/Installer/Linux/titan-report-viewer.desktop" DESTINATION share/applications)
install(FILES "${PROJECT_SOURCE_DIR}/Installer/Linux/titan-monitor.xml" DESTINATION share/mime/packages)
install(FILES "${PROJECT_SOURCE_DIR}/Dashboard/assets/titan-logo.png" DESTINATION share/pixmaps RENAME titan-monitor.png)
