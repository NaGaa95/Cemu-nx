# libusbhsfs for the Switch 2 (FAT, exFAT, NTFS). It has another usb:hs than the Switch: libnx's requests are never answered there,
# nor any later service lookup until a restart. usb_hs2.c, scsi_switch2.c and manager_switch2.inc take the place of what
# libusbhsfs does with usb:hs, and it keeps the file systems.
#
# USBHS2_GUARD_FILE names a file on the SD card (usb_guard.c).

set(USBHSFS_SWITCH2_DIR "${CMAKE_CURRENT_LIST_DIR}")
if(NOT USBHSFS_SWITCH2_PATCHES)
  set(USBHSFS_SWITCH2_PATCHES libusbhsfs-fixes libusbhsfs-root libusbhsfs-switch2)
endif()

set(USBHSFS_GPL OFF CACHE BOOL "" FORCE)
set(USBHSFS_NTFS ON CACHE BOOL "" FORCE)
set(USBHSFS_EXT4 OFF CACHE BOOL "" FORCE)
set(USBHSFS_SXOS_DISABLE ON CACHE BOOL "" FORCE)
set(USBHSFS_EXAMPLES OFF CACHE BOOL "" FORCE)

# Applies the patches to libusbhsfs's sources.
function(usbhsfs_switch2_patch source)
  find_package(Git REQUIRED)
  set(all "")
  foreach(name IN LISTS USBHSFS_SWITCH2_PATCHES)
    file(SHA256 "${USBHSFS_SWITCH2_DIR}/${name}.patch" hash)
    string(APPEND all "${hash}\n")
  endforeach()
  set(applied "")
  if(EXISTS "${source}/.switch2-patches")
    file(READ "${source}/.switch2-patches" applied)
  endif()
  if(applied STREQUAL all)
    return()
  endif()
  # (git takes nothing in a folder of another repository)
  get_filename_component(parent "${source}" DIRECTORY)
  set(git "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${parent}" "${GIT_EXECUTABLE}" -c "safe.directory=*")
  if(EXISTS "${source}/.git")
    execute_process(COMMAND ${git} checkout --quiet --force HEAD -- . WORKING_DIRECTORY "${source}")
  endif()
  foreach(name IN LISTS USBHSFS_SWITCH2_PATCHES)
    execute_process(COMMAND ${git} apply --ignore-whitespace "${USBHSFS_SWITCH2_DIR}/${name}.patch"
      WORKING_DIRECTORY "${source}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
      message(FATAL_ERROR "Could not apply ${name}.patch to ${source}")
    endif()
  endforeach()
  file(WRITE "${source}/.switch2-patches" "${all}")
endfunction()

# Gives the target of the patched sources what is in this folder.
function(usbhsfs_switch2_target target source)
  if(NOT USBHS2_GUARD_FILE)
    message(FATAL_ERROR "USBHS2_GUARD_FILE is not set")
  endif()
  get_target_property(sources ${target} SOURCES)
  list(REMOVE_ITEM sources source/usbhsfs_request.c source/usbhsfs_scsi.c)
  list(APPEND sources
    "${USBHSFS_SWITCH2_DIR}/scsi_switch2.c"
    "${USBHSFS_SWITCH2_DIR}/usb_guard.c"
    "${USBHSFS_SWITCH2_DIR}/usb_hs2.c")
  set_target_properties(${target} PROPERTIES SOURCES "${sources}")
  target_include_directories(${target} PRIVATE "${USBHSFS_SWITCH2_DIR}" "${source}/source")
  # (in case the program has a FatFs of its own)
  target_compile_definitions(${target} PRIVATE "USBHS2_GUARD_FILE=\"${USBHS2_GUARD_FILE}\"" get_fattime=usbhsfs_get_fattime)
endfunction()

# Makes the target libusbhsfs from the revision that the patches are for.
function(usbhsfs_switch2_fetch)
  include(FetchContent)
  FetchContent_Declare(libusbhsfs
    GIT_REPOSITORY https://github.com/ITotalJustice/libusbhsfs.git
    GIT_TAG 625269b7725a6e2a3f2724e8d45b602c1b20ead5)
  FetchContent_MakeAvailable(libusbhsfs)
  usbhsfs_switch2_patch("${libusbhsfs_SOURCE_DIR}")
  usbhsfs_switch2_target(libusbhsfs "${libusbhsfs_SOURCE_DIR}")
  set(USBHSFS_SWITCH2_SOURCE_DIR "${libusbhsfs_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
