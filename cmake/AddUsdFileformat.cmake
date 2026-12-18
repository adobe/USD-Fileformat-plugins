# Empty list that will be populated with the sandboxed file formats
set(USD_FILEFORMATS_SANDBOXED_EXTENSIONS)

function(_collect_sandboxed_sdfmetadata PLUGINFO_FILE)
    if(NOT EXISTS "${PLUGINFO_FILE}")
        return()
    endif()
    file(READ "${PLUGINFO_FILE}" _content)
    string(JSON _sdfmeta ERROR_VARIABLE _err GET "${_content}" Plugins 0 Info SdfMetadata)
    if(_err OR NOT _sdfmeta)
        return()
    endif()

    get_property(_acc GLOBAL PROPERTY USD_FILEFORMATS_SANDBOXED_SDFMETADATA)
    if(NOT _acc)
        set(_acc "{}")
    endif()

    string(JSON _count LENGTH "${_sdfmeta}")
    if(_count GREATER 0)
        math(EXPR _last "${_count} - 1")
        foreach(_i RANGE ${_last})
            string(JSON _field MEMBER "${_sdfmeta}" ${_i})
            string(JSON _def   GET    "${_sdfmeta}" "${_field}")
            string(JSON _existing ERROR_VARIABLE _get_err GET "${_acc}" "${_field}")
            if(NOT _get_err AND NOT "${_existing}" STREQUAL "${_def}")
                message(WARNING
                    "Sandboxed SdfMetadata field '${_field}' is declared with diverging "
                    "definitions across formats; using the last one (from ${PLUGINFO_FILE}).")
            endif()
            string(JSON _acc   SET    "${_acc}" "${_field}" "${_def}")
        endforeach()
    endif()

    set_property(GLOBAL PROPERTY USD_FILEFORMATS_SANDBOXED_SDFMETADATA "${_acc}")
endfunction()

# Add a new file format to the build. This macro will add the relevant subdirectory and determine
# if the format should be sandboxed. If it is, it will add the extensions to the
# USD_FILEFORMATS_SANDBOXED_EXTENSIONS list and create relevant variables.
#
# New variables:
# - USD${FILEFORMAT}_DESTINATION: Where the fileformat libraries will be installed. This will be
#                                 either bin/plugin/usd (for regular fileformats) or
#                                 bin/plugin_sandboxed/usd (for sandboxed fileformats).
#                                 Example: USDFBX_DESTINATION
#
# This function also requires the fileformat CMakeLists.txt to set ${FILEFORMAT}_EXT_LIST to a
# list of extensions that the format supports. These must be case sensitive, so the sandbox proxy
# resolver can find all variants of a file extension.
#
# @param SUBDIRECTORY_NAME The name of the subdirectory to add.
# @param SANDBOXED True if the fileformat should be sandboxed, false otherwise.
macro(add_usd_fileformat SUBDIRECTORY_NAME SANDBOXED)
    # Ensure the format name is uppercase for use in variables
    string(TOUPPER ${SUBDIRECTORY_NAME} FILEFORMAT)
    if(NOT DEFINED USD${FILEFORMAT}_DESTINATION)
        if (${SANDBOXED})
            set(USD${FILEFORMAT}_DESTINATION "plugin_sandboxed/usd")
            # Set before add_subdirectory so the child scope can read it
            set(_FILEFORMAT_SANDBOXED TRUE)
        else()
            set(USD${FILEFORMAT}_DESTINATION "plugin/usd")
            set(_FILEFORMAT_SANDBOXED FALSE)
        endif()
    endif()

    add_subdirectory(${SUBDIRECTORY_NAME})

    # The fileformat CMakeLists.txt should have set ${FILEFORMAT}_EXT_LIST, so we can save it
    if (${SANDBOXED})
        if (NOT DEFINED ${FILEFORMAT}_EXT_LIST)
            message(FATAL_ERROR "The fileformat ${FILEFORMAT} does not define the "
                                "${FILEFORMAT}_EXT_LIST variable required for sandboxing.")
        endif()
        list(APPEND USD_FILEFORMATS_SANDBOXED_EXTENSIONS ${${FILEFORMAT}_EXT_LIST})
        _collect_sandboxed_sdfmetadata(
            "${CMAKE_CURRENT_SOURCE_DIR}/${SUBDIRECTORY_NAME}/src/plugInfo.json.in")
    endif()
endmacro()
