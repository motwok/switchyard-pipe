# SPDX-License-Identifier: AGPL-3.0-or-later
# Embeds the catalogs as byte arrays (L10N-2, E-58).
# Usage: cmake -DL10N=<dir> -DOUT=<file> -P GenCatalogs.cmake
set(out "// Generated from l10n/*.po; do not edit.\n")
foreach(tag IN ITEMS en-US de-DE)
  file(READ "${L10N}/${tag}.po" hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  string(REPLACE "-" "_" name "${tag}")
  string(TOLOWER "${name}" name)
  string(APPEND out "const unsigned char catalog_${name}[] = {${bytes}};\n")
endforeach()
if(EXISTS "${OUT}")
  file(READ "${OUT}" old)
else()
  set(old "")
endif()
if(NOT old STREQUAL out)
  file(WRITE "${OUT}" "${out}")
endif()
