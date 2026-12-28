# Fixes to clap-wrapper 0.18.0. Runs in its source folder, and can run twice without harm. An edit that no longer finds
# its text stops the build, so an update of the wrapper cannot silently drop a fix.
function(patch file from to)
  file(READ "${file}" text)
  string(FIND "${text}" "${to}" done)
  if(done GREATER_EQUAL 0)
    return()
  endif()
  string(FIND "${text}" "${from}" found)
  if(found LESS 0)
    message(FATAL_ERROR "clap-wrapper has changed: cannot find \"${from}\" in ${file}")
  endif()
  string(REPLACE "${from}" "${to}" text "${text}")
  file(WRITE "${file}" "${text}")
endfunction()

# Paths in custom commands are not quoted, so it cannot build in a folder whose name contains an apostrophe
# ("Beleth'sSimplePlugins").
patch(cmake/shared_prologue.cmake "add_custom_command(" "add_custom_command(VERBATIM ")
patch(cmake/wrap_auv2.cmake "add_custom_command(" "add_custom_command(VERBATIM ")

# Audio Units sent every MIDI message at the start of the block, whatever its time. Hosts expect sample offsets.
set(classes src/detail/auv2/auv2_base_classes.h)
patch(${classes} "  void clear();\n  const clap_note_port_info _info;"
                 "  void clear();\n  uint32_t _frame = 0;\n  const clap_note_port_info _info;")
patch(${classes} "sizeof(_buffer), _current, 0, " "sizeof(_buffer), _current, _frame, ")
patch(${classes} "_umpCurrent, 0, 1, &word" "_umpCurrent, _frame, 1, &word")
patch(${classes} "_umpCurrent, 0, 2, words" "_umpCurrent, _frame, 2, words")
patch(src/wrapasauv2.cpp "  // port index maps back to MIDI out\n"
                         "  for (auto &i : _midi_outports) i->_frame = event.header.time;\n  // port index maps back to MIDI out\n")
