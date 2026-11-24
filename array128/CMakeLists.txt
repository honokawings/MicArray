cmake_minimum_required(VERSION 3.21)
project(MicArray128 VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network Multimedia MultimediaWidgets Test)
qt_standard_project_setup()
# Keep the Windows executable and runtime DLLs together in the independent package.
set(CMAKE_INSTALL_BINDIR ".")

# Only protocol-independent algorithms are shared with the 48-channel application.
set(SHARED_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../src)
add_library(Array128Core STATIC
    src/protocol.cpp src/diagnostics.cpp src/hardwareprofile.cpp src/geometry.cpp src/dsp.cpp src/localizationfft.cpp
    src/recorder.cpp src/pipeline.cpp src/mainwindow.cpp src/mainwindowfusion.cpp src/mainwindowcalibration.cpp src/views.cpp src/cameraprofile.cpp src/channelmaskwidget.cpp src/fusionmodel.cpp
    src/fusionworker.cpp src/fusioncontext.cpp src/fusionpackagecheck.cpp src/videosource.cpp src/mvidprotocol.cpp src/mvidreceiver.cpp
    src/sys3protocol.cpp src/audiouartprotocol.cpp src/sys3client.cpp src/sys3panel.cpp src/channelcalibration.cpp
    ${SHARED_ROOT}/analysis/radix2fft.cpp
    ${SHARED_ROOT}/analysis/arraygeometry.cpp
    ${SHARED_ROOT}/analysis/directionprojection.cpp
    ${SHARED_ROOT}/analysis/cameraviewcalibrator.cpp
    ${SHARED_ROOT}/media/wienernoisereducer.cpp
    ${SHARED_ROOT}/media/bandpassfilter.cpp
    ${SHARED_ROOT}/media/logmmseprocessor.cpp
    ${SHARED_ROOT}/media/automaticgaincontrol.cpp
    ${SHARED_ROOT}/media/audiomonitorbuffer.cpp
)
target_include_directories(Array128Core PUBLIC src ${SHARED_ROOT})
target_link_libraries(Array128Core PUBLIC Qt6::Core Qt6::Gui Qt6::Widgets
    Qt6::Network Qt6::Multimedia Qt6::MultimediaWidgets)
qt_add_resources(Array128Core reference PREFIX /m128 FILES resources/selftest_pcm.bin resources/check.svg resources/up.svg resources/down.svg)
qt_add_executable(MicArray128 WIN32 src/main.cpp)
target_link_libraries(MicArray128 PRIVATE Array128Core)
add_executable(m128_srp_export tools/srp_export.cpp)
target_link_libraries(m128_srp_export PRIVATE Array128Core)
enable_testing()
# Qt Windows test executables may not expose console output. Always retain reports.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-results")
function(m128_add_test name target)
    add_test(NAME ${name} COMMAND ${target}
        -o "${CMAKE_CURRENT_BINARY_DIR}/test-results/${name}.txt,txt"
        -o "${CMAKE_CURRENT_BINARY_DIR}/test-results/${name}.xml,junitxml")
endfunction()
qt_add_executable(test_array128 tests/test_array128.cpp ${SHARED_ROOT}/analysis/wavefilereader.cpp)
target_link_libraries(test_array128 PRIVATE Array128Core Qt6::Test)
target_compile_definitions(test_array128 PRIVATE M128_TEST_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
m128_add_test(array128_core test_array128)
qt_add_executable(test_array128_imaging tests/test_imaging.cpp)
target_link_libraries(test_array128_imaging PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_imaging test_array128_imaging)
qt_add_executable(test_array128_fusion tests/test_fusion.cpp)
target_link_libraries(test_array128_fusion PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_fusion test_array128_fusion)
set_tests_properties(array128_fusion PROPERTIES TIMEOUT 30)
qt_add_executable(test_array128_fusionworker tests/test_fusionworker.cpp)
target_link_libraries(test_array128_fusionworker PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_fusionworker test_array128_fusionworker)
set_tests_properties(array128_fusionworker PROPERTIES TIMEOUT 30)
qt_add_executable(test_array128_fusioncontext tests/test_fusioncontext.cpp)
target_link_libraries(test_array128_fusioncontext PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_fusioncontext test_array128_fusioncontext)
qt_add_executable(test_array128_fusionpipeline tests/test_fusionpipeline.cpp)
target_link_libraries(test_array128_fusionpipeline PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_fusionpipeline test_array128_fusionpipeline)
set_tests_properties(array128_fusionpipeline PROPERTIES TIMEOUT 20)
qt_add_executable(test_array128_camera_contract tests/test_camera_contract.cpp)
target_link_libraries(test_array128_camera_contract PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_camera_contract test_array128_camera_contract)
set_tests_properties(array128_camera_contract PROPERTIES TIMEOUT 20)
qt_add_executable(test_array128_mvid tests/test_mvid.cpp)
target_link_libraries(test_array128_mvid PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_mvid test_array128_mvid)
set_tests_properties(array128_mvid PROPERTIES TIMEOUT 30)
qt_add_executable(test_array128_avtransport tests/test_avtransport.cpp)
target_link_libraries(test_array128_avtransport PRIVATE Array128Core Qt6::Test)
m128_add_test(array128_avtransport test_array128_avtransport)
set_tests_properties(array128_avtransport PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
# These suites include synthetic signal generation, calibration and real-time
# UDP/recording checks, not just one localization call. Leave room for slower
# hosts and the optional 30-second soak; keep the per-frame 100 ms gate intact.
# Do not let ctest -j (or CTEST_PARALLEL_LEVEL) make these CPU budgets compete.
set_tests_properties(array128_imaging PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
get_target_property(M128_QT_CORE Qt6::Core IMPORTED_LOCATION_RELEASE)
get_filename_component(M128_QT_BIN "${M128_QT_CORE}" DIRECTORY)
set_tests_properties(array128_core array128_camera_contract PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=${M128_QT_BIN}/../plugins/platforms"
    TIMEOUT 120 RUN_SERIAL TRUE)
# Set the runtime search path per test, not only in the launching shell. CTest
# restores environment variables between tests; inherited Path/PATH variants on
# Windows can otherwise select an unrelated MSYS/Qt runtime for the next test.
if(WIN32)
    string(REPLACE ";" "\\;" M128_TEST_PATH "${M128_QT_BIN};$ENV{PATH}")
    set_property(TEST array128_core array128_imaging array128_fusion array128_fusionworker array128_fusioncontext array128_fusionpipeline array128_camera_contract array128_mvid array128_avtransport APPEND PROPERTY ENVIRONMENT "PATH=${M128_TEST_PATH}")
    if(EXISTS "$ENV{WINDIR}/Fonts/msyh.ttc")
        set_property(TEST array128_core APPEND PROPERTY ENVIRONMENT "M128_FONT=$ENV{WINDIR}/Fonts/msyh.ttc")
    endif()
endif()
install(TARGETS MicArray128 RUNTIME DESTINATION .)
qt_generate_deploy_app_script(TARGET MicArray128 OUTPUT_SCRIPT deploy_script NO_UNSUPPORTED_PLATFORM_ERROR)
install(CODE "set(QT_DEPLOY_BIN_DIR \".\")")
install(SCRIPT ${deploy_script})
