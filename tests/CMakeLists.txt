get_property(plugins GLOBAL PROPERTY BELETH_PLUGINS)
list(TRANSFORM plugins PREPEND beleth-)

foreach(name test_core test_plugins test_midi test_host screenshots benchmark preset_doc)
  add_executable(beleth_${name} ${name}.cpp)
  target_link_libraries(beleth_${name} PRIVATE beleth-core ${plugins} beleth-warnings)
endforeach()
target_include_directories(beleth_screenshots SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/stb")

# One CTest entry per group, so `ctest -j` runs them side by side.
add_test(NAME core COMMAND beleth_test_core)
foreach(group all_ trim_ gate_ echo_ compressor_ limiter_ eq_ reverb_ multiband_ synth_ convolver_ chorus_ phaser_ tremolo_
        saturator_ transient_ tone_ meter_ pitch_ spectral_ tune_ vocoder_ sampler_ drums_ trigger_ surround_ network_)
  add_test(NAME ${group} COMMAND beleth_test_plugins ${group})
endforeach()
add_test(NAME midi COMMAND beleth_test_midi)
add_test(NAME host COMMAND beleth_test_host)
add_test(NAME windows_draw COMMAND beleth_screenshots "${CMAKE_CURRENT_BINARY_DIR}")
add_test(NAME preset_doc COMMAND beleth_preset_doc --check "${PROJECT_SOURCE_DIR}/docs/presets.md")

# Tests never talk to other computers.
set_tests_properties(all_ network_ host PROPERTIES ENVIRONMENT "BELETH_NETWORK_LOCAL=1")
# Runs in real time, so nothing else may keep the computer busy meanwhile.
set_tests_properties(network_ PROPERTIES RUN_SERIAL ON)

if(APPLE AND BELETH_BUILD_PLUGINS)
  add_executable(beleth_test_audio_unit test_audio_unit.mm)
  target_compile_options(beleth_test_audio_unit PRIVATE -fobjc-arc)
  target_link_libraries(beleth_test_audio_unit PRIVATE beleth-warnings "-framework AudioToolbox" "-framework CoreMIDI"
                                                       "-framework Foundation")
  foreach(plugin ${plugins})
    add_dependencies(beleth_test_audio_unit ${plugin}_auv2)
  endforeach()
  add_test(NAME audio_unit COMMAND beleth_test_audio_unit "${PROJECT_BINARY_DIR}/plugins")
endif()
