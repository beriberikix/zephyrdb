# SPDX-License-Identifier: Apache-2.0
#
# Register the lits-zephyr module for apps that enable CONFIG_ZDB_LITS.
#
# West workspaces built from zephyrdb's west.yml discover it on their own
# (modules/lib/lits). This covers the other layouts: an explicit
# LITS_ZEPHYR_DIR (CMake or environment), or a checkout next to zephyrdb.
# Registering a module west already found is harmless.

if(NOT LITS_ZEPHYR_DIR AND DEFINED ENV{LITS_ZEPHYR_DIR})
  set(LITS_ZEPHYR_DIR $ENV{LITS_ZEPHYR_DIR})
endif()

set(_zdb_root ${CMAKE_CURRENT_LIST_DIR}/..)
foreach(candidate
    ${LITS_ZEPHYR_DIR}
    ${_zdb_root}/../modules/lib/lits
    ${_zdb_root}/../lits-zephyr)
  if(EXISTS ${candidate}/zephyr/module.yml)
    list(APPEND EXTRA_ZEPHYR_MODULES ${candidate})
    break()
  endif()
endforeach()
