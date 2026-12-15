include(FetchContent)

FetchContent_Declare(titan_imgui
    URL https://codeload.github.com/ocornut/imgui/zip/4806a1924ff6181180bf5e4b8b79ab4394118875
    URL_HASH SHA256=a4b4845ed6736328083c896c5057ef51219455ceb6f908338adee0c84524805a)
FetchContent_Declare(titan_implot
    URL https://codeload.github.com/epezent/implot/zip/4707b245fbcd69075b1a8a74fa8d2435561b3134
    URL_HASH SHA256=3599a325d846b36e686ddb6573e809d98994b29eb703d895620e7efafa10ad44)
FetchContent_MakeAvailable(titan_imgui titan_implot)

add_library(titan_dashboard_gui STATIC
    "${titan_imgui_SOURCE_DIR}/imgui.cpp"
    "${titan_imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${titan_imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${titan_imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${titan_imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${titan_imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
    "${titan_implot_SOURCE_DIR}/implot.cpp"
    "${titan_implot_SOURCE_DIR}/implot_items.cpp")
target_include_directories(titan_dashboard_gui SYSTEM PUBLIC
    "${titan_imgui_SOURCE_DIR}"
    "${titan_imgui_SOURCE_DIR}/backends"
    "${titan_implot_SOURCE_DIR}")
target_compile_definitions(titan_dashboard_gui PUBLIC ImDrawIdx=unsigned\ int)
target_link_libraries(titan_dashboard_gui PUBLIC d3d11 dxgi d3dcompiler dwmapi)

enable_language(RC)
add_library(titan_dashboard_icon OBJECT TitanDashboard.rc)
set_source_files_properties(TitanDashboard.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/TitanDashboard.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/titan-logo.png")
add_executable(TitanDashboard WIN32 Dashboard.cpp Native.cpp Theme.cpp Workspace.cpp Session.cpp Performance.cpp ProcessActions.cpp
    DriverProcess.cpp ExecutionActions.cpp ProcessIcons.cpp DriverDetails.cpp DriverIdentity.cpp DriverProfileView.cpp NetworkActivity.cpp TraceOverview.cpp
    PacketDecode.cpp PacketFile.cpp PacketInspector.cpp PacketTcp.cpp
    TlsCrypto.cpp TlsRecords.cpp WfpCapture.cpp $<TARGET_OBJECTS:titan_dashboard_icon>)
target_compile_features(TitanDashboard PRIVATE cxx_std_23)
target_compile_definitions(TitanDashboard PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(TitanDashboard PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(TitanDashboard PRIVATE titan_correlation titan_storage titan_dashboard_gui
    comdlg32 shell32 ole32 oleaut32 wbemuuid pdh iphlpapi advapi32 gdi32 ws2_32 uuid bcrypt
    wintrust crypt32 version windowscodecs titan_symbols)
if(MINGW)
    target_link_options(TitanDashboard PRIVATE -municode)
endif()

install(TARGETS TitanDashboard RUNTIME DESTINATION bin COMPONENT dashboard)
if(BUILD_TESTING)
    add_executable(TitanProcessIconTests "${PROJECT_SOURCE_DIR}/Tests/ProcessIcons.cpp" ProcessIcons.cpp)
    target_compile_features(TitanProcessIconTests PRIVATE cxx_std_23)
    target_include_directories(TitanProcessIconTests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(TitanProcessIconTests PRIVATE titan_dashboard_gui shell32 gdi32)
    add_test(NAME process-icons COMMAND TitanProcessIconTests)
    add_executable(TitanProcessNetworkTests "${PROJECT_SOURCE_DIR}/Tests/ProcessNetwork.cpp")
    target_include_directories(TitanProcessNetworkTests PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME process-network COMMAND TitanProcessNetworkTests)
    add_executable(TitanProcessActionTests "${PROJECT_SOURCE_DIR}/Tests/ProcessActions.cpp"
        ProcessActions.cpp DriverProcess.cpp ExecutionActions.cpp)
    target_include_directories(TitanProcessActionTests PRIVATE "${PROJECT_SOURCE_DIR}")
    titan_unicode(TitanProcessActionTests)
    add_test(NAME process-action COMMAND TitanProcessActionTests)
    add_executable(TitanNativeTlsTests "${PROJECT_SOURCE_DIR}/Tests/NativeTls.cpp" TlsCrypto.cpp)
    target_compile_features(TitanNativeTlsTests PRIVATE cxx_std_23)
    target_include_directories(TitanNativeTlsTests PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(TitanNativeTlsTests PRIVATE bcrypt)
    add_test(NAME native-tls COMMAND TitanNativeTlsTests)
    add_executable(TitanWfpLiveSmoke "${PROJECT_SOURCE_DIR}/Tests/LiveWfp.cpp" WfpCapture.cpp)
    target_include_directories(TitanWfpLiveSmoke PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(TitanWfpLiveSmoke PRIVATE advapi32 ws2_32)
    titan_unicode(TitanWfpLiveSmoke)
    install(TARGETS TitanProcessNetworkTests TitanProcessActionTests TitanNativeTlsTests TitanWfpLiveSmoke RUNTIME DESTINATION Validation)
endif()
install(FILES "${titan_imgui_SOURCE_DIR}/LICENSE.txt" DESTINATION licenses RENAME Dear-ImGui.txt COMPONENT dashboard)
install(FILES "${titan_implot_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME ImPlot.txt COMPONENT dashboard)
