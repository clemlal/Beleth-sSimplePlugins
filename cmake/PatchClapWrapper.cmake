# clap-wrapper 0.18.0 does not quote paths in its custom commands, so it cannot build in a folder whose name contains
# an apostrophe ("Beleth'sSimplePlugins"). VERBATIM fixes that. Runs in the clap-wrapper source folder.
foreach(file cmake/shared_prologue.cmake cmake/wrap_auv2.cmake)
  file(READ "${file}" text)
  if(NOT text MATCHES "add_custom_command\\(VERBATIM")
    string(REPLACE "add_custom_command(" "add_custom_command(VERBATIM " text "${text}")
    file(WRITE "${file}" "${text}")
  endif()
endforeach()
