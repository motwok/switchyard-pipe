# SPDX-License-Identifier: AGPL-3.0-or-later
# Converts a catalog to a macOS Localizable.strings file (L10N-2); both use C escapes.
# Usage: cmake -DPO=<file> -DOUT=<file> -P GenStrings.cmake
file(STRINGS "${PO}" lines ENCODING UTF-8)
set(out "/* Generated from ${PO}; do not edit. */\n")
set(id "")
foreach(line IN LISTS lines)
  if(line MATCHES "^msgid \"(.*)\"$")
    set(id "${CMAKE_MATCH_1}")
  elseif(line MATCHES "^msgstr \"(.*)\"$")
    if(NOT id STREQUAL "")
      string(APPEND out "\"${id}\" = \"${CMAKE_MATCH_1}\";\n")
    endif()
    set(id "")
  endif()
endforeach()
file(WRITE "${OUT}" "${out}")
