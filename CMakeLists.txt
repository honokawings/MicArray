cmake_minimum_required(VERSION 3.19)
project(MicArray LANGUAGES CXX)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network Multimedia Test Concurrent)

qt_standard_project_setup()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(WIN32)
    get_filename_component(compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    string(REPLACE ";" "\;" test_path "$ENV{PATH}")
    set(test_environment "PATH=$<TARGET_FILE_DIR:Qt6::Core>\;${compiler_bin}\;${test_path}")
endif()

set(MICARRAY_SOURCES
    src/analysis/arraygeometry.cpp
    src/analysis/audioanalysisworker.cpp
    src/analysis/calibrationprofile.cpp
    src/analysis/cameraviewcalibrator.cpp
    src/analysis/directionprojection.cpp
    src/analysis/gccphatlocator.cpp
    src/analysis/livelocalizationworker.cpp
    src/analysis/neuralsrppeakrefiner.cpp
    src/analysis/radix2fft.cpp
    src/analysis/robustsrpphatscorer.cpp
    src/analysis/soundsourcelocatorregistry.cpp
    src/analysis/wavefilereader.cpp
    src/app/appsettings.cpp
    src/app/logger.cpp
    src/control/controlvalues.cpp
    src/control/directioncontrolmapper.cpp
    src/device/deviceclient.cpp
    src/device/networkworker.cpp
    src/diagnostics/alertcoalescer.cpp
    src/diagnostics/diagnosticexporter.cpp
    src/media/audioframedecoder.cpp
    src/media/audiomonitorbuffer.cpp
    src/media/automaticgaincontrol.cpp
    src/media/audioprocessor.cpp
    src/media/audiorecorder.cpp
    src/media/avsession.cpp
    src/media/bandpassfilter.cpp
    src/media/channelgainprocessor.cpp
    src/media/fractionaldelaybeamformer.cpp
    src/media/externalreferenceinput.cpp
    src/media/gainprofilestore.cpp
    src/media/logmmseprocessor.cpp
    src/media/mediaframequeue.cpp
    src/media/multichannelwavwriter.cpp
    src/media/noisereductionframedecoder.cpp
    src/media/noisereductiontypes.cpp
    src/media/noisereductionworker.cpp
    src/media/livedirectionalbeamformer.cpp
    src/media/liveresidualreferences.cpp
    src/media/livebackgroundsuppressor.cpp
    src/media/livespeechpostfilter.cpp
    src/media/spatialspeechfilter.cpp
    src/media/wienernoisereducer.cpp
    src/media/videodecoder.cpp
    src/monitoring/healthmonitor.cpp
    src/protocol/protocolcodec.cpp
    src/protocol/protocolworker.cpp
    src/ui/arraylevelwidget.cpp
    src/ui/coefficientpad.cpp
    src/ui/developeraccess.cpp
    src/ui/livelocalizationview.cpp
    src/ui/livelocalizationpage.cpp
    src/ui/noisereductionvideowidget.cpp
    src/ui/noisereductionpage.cpp
    src/ui/powerspectrumwidget.cpp
    src/ui/monitoroutputpanel.cpp
    src/ui/parameterslider.cpp
    src/ui/workspacesplitter.cpp
    src/ui/displayformat.cpp
    src/ui/mainwindow.cpp
    src/ui/uitheme.cpp
    src/ui/videopreviewwidget.cpp
)

set(MICARRAY_HEADERS
    src/analysis/arraygeometry.h
    src/analysis/audioanalysisworker.h
    src/analysis/calibrationprofile.h
    src/analysis/cameraviewcalibrator.h
    src/analysis/directionprojection.h
    src/analysis/gccphatlocator.h
    src/analysis/isoundsourcelocator.h
    src/analysis/ispatialresponseprovider.h
    src/analysis/localizationtypes.h
    src/analysis/livelocalizationworker.h
    src/analysis/neuralmodeldata.h
    src/analysis/neuralsrppeakrefiner.h
    src/analysis/radix2fft.h
    src/analysis/robustsrpphatscorer.h
    src/analysis/soundsourcelocatorregistry.h
    src/analysis/wavefilereader.h
    src/app/appsettings.h
    src/app/logger.h
    src/control/controlvalues.h
    src/control/directioncontrolmapper.h
    src/device/deviceclient.h
    src/device/networkworker.h
    src/diagnostics/alertcoalescer.h
    src/diagnostics/diagnosticexporter.h
    src/media/audioframedecoder.h
    src/media/audiomonitorbuffer.h
    src/media/automaticgaincontrol.h
    src/media/audioprocessor.h
    src/media/audiorecorder.h
    src/media/avsession.h
    src/media/bandpassfilter.h
    src/media/channelgainprocessor.h
    src/media/fractionaldelaybeamformer.h
    src/media/externalreferenceinput.h
    src/media/gainprofilestore.h
    src/media/logmmseprocessor.h
    src/media/mediaframequeue.h
    src/media/multichannelwavwriter.h
    src/media/noisereductionframedecoder.h
    src/media/noisereductiontypes.h
    src/media/noisereductionworker.h
    src/media/livedirectionalbeamformer.h
    src/media/liveresidualreferences.h
    src/media/livebackgroundsuppressor.h
    src/media/livespeechpostfilter.h
    src/media/spatialspeechfilter.h
    src/media/wienernoisereducer.h
    src/media/videodecoder.h
    src/monitoring/healthmonitor.h
    src/protocol/protocolcodec.h
    src/protocol/protocolworker.h
    src/ui/arraylevelwidget.h
    src/ui/coefficientpad.h
    src/ui/developeraccess.h
    src/ui/livelocalizationview.h
    src/ui/livelocalizationpage.h
    src/ui/noisereductionvideowidget.h
    src/ui/noisereductionpage.h
    src/ui/powerspectrumwidget.h
    src/ui/monitoroutputpanel.h
    src/ui/parameterslider.h
    src/ui/workspacesplitter.h
    src/ui/displayformat.h
    src/ui/mainwindow.h
    src/ui/uitheme.h
    src/ui/videopreviewwidget.h
)

list(TRANSFORM MICARRAY_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
list(TRANSFORM MICARRAY_HEADERS PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")

qt_add_executable(MicArray
    WIN32 MACOSX_BUNDLE
    main.cpp
)

enable_testing()

qt_add_resources(workspace_icons src/ui/workspaceicons.qrc)
add_library(MicArrayCore STATIC
    ${workspace_icons}
    ${MICARRAY_SOURCES}
    ${MICARRAY_HEADERS}
)
target_include_directories(MicArrayCore PUBLIC src)
target_link_libraries(MicArrayCore
    PUBLIC
        Qt::Core
        Qt::Gui
        Qt::Widgets
        Qt::Network
        Qt::Multimedia
        Qt::Concurrent
)
target_link_libraries(MicArray PRIVATE MicArrayCore)

function(add_micarray_test name source)
    qt_add_executable(${name} ${source})
    set_target_properties(${name} PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(${name} PRIVATE MicArrayCore Qt::Test)
    add_test(NAME ${name} COMMAND ${name} -o -,txt -o "${CMAKE_CURRENT_BINARY_DIR}/${name}-results.txt,txt")
    if(WIN32)
        set_tests_properties(${name} PROPERTIES ENVIRONMENT "${test_environment}")
    endif()
endfunction()

add_micarray_test(test_protocol tests/protocol/test_protocolcodec.cpp)
add_micarray_test(test_device tests/device/test_deviceclient.cpp)
add_micarray_test(test_media tests/media/test_media.cpp)
add_micarray_test(test_app tests/app/test_app.cpp)
add_micarray_test(test_ui tests/ui/test_dashboard.cpp)
add_micarray_test(test_analysis tests/analysis/test_audioanalysis.cpp)
add_micarray_test(test_avsession tests/media/test_avsession.cpp)
add_micarray_test(test_developeraccess tests/ui/test_developeraccess.cpp)
add_micarray_test(test_processingworkspace tests/ui/test_processingworkspace.cpp)
add_micarray_test(test_arraylevelwidget tests/ui/test_arraylevelwidget.cpp)

qt_add_executable(train_neural_srp_peak
    tools/train_neural_srp_peak.cpp
)
set_target_properties(train_neural_srp_peak PROPERTIES
    EXCLUDE_FROM_ALL TRUE
)
target_link_libraries(train_neural_srp_peak PRIVATE MicArrayCore Qt::Core)

install(TARGETS MicArray
    BUNDLE  DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

qt_generate_deploy_app_script(
    TARGET MicArray
    OUTPUT_SCRIPT deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR
)
install(SCRIPT ${deploy_script})
