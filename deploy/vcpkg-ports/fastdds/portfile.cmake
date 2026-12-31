# The vcpkg port of Fast DDS 3.6.3 with five more patches (docs/architecture/messaging.md):
# zombie-port-writers.patch tells whoever still writes to the shared-memory port of a
# killed process that the port is dead. Without it they write to the removed segment for
# good if the process was killed while it was reading, and its successor hears nothing.
# tcp-port-before-connect.patch makes a TCP client name the port it wants before it
# connects. The other way round it takes no notice of a server that answers in between,
# and is connected and hears nothing for good.
# remove-this-change.patch has a reader take out of its history the very change it was
# given, and not one that has the same name or stands where it should. Without it a take
# never comes back once a writer that was away for longer than its lease, and is matched
# again, has sent once more what the reader had not taken yet.
# clients-that-come-later.patch is about a client that a discovery server heard of from another
# server before the client came to it: the server watches it from then on, and tells it and the
# others of each other. Without it, once every server was restarted, a client that dies stays
# matched in some or all of the others for good.
# announced-again.patch has a discovery server let go of an announcement of itself that says
# nothing new, as it makes one whenever its list of servers changes. Without it the server
# may not notice that a newcomer has its announcement, and never tells it of its own writers
# and readers: the newcomer, an engine or another server, is deaf to it for good.
# not-yet-matched.patch has a discovery server wait for the ack of a participant that is in its
# database and not yet matched: one that came up together with it could stay deaf to it for good.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO eProsima/Fast-DDS
    REF "v${VERSION}"
    SHA512 b92c01ac2cd5c921f313ea02ffd8c63d35c84934366d5855f518caf9751fbf65610a6bd46e2550d6fdf33a80c7ddf8bb511fddf3dc96b356a4a961dc8696ac5c
    HEAD_REF master
    PATCHES
        fix-deps.patch
        disable-autolink.patch
        pdb-file.patch
        disable-test.patch
        disable-werror.patch
        zombie-port-writers.patch
        tcp-port-before-connect.patch
        remove-this-change.patch
        clients-that-come-later.patch
        announced-again.patch
        not-yet-matched.patch
)

set(extra_opts "")
if (VCPKG_TARGET_IS_WINDOWS AND VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    # when cross-compiling, try_run will not work.
    set(extra_opts
        -DSM_RUN_RESULT=TRUE
        -DSM_RUN_RESULT__TRYRUN_OUTPUT=
    )
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DSECURITY=ON
        -DFORCE_CXX=14 # foonathan memory debug needs C++14 constexpr
        ${extra_opts}
)

vcpkg_cmake_install()
vcpkg_copy_pdbs()

vcpkg_cmake_config_fixup(CONFIG_PATH share/fastdds/cmake)

if(VCPKG_TARGET_IS_WINDOWS)
    vcpkg_copy_tools(TOOL_NAMES "fast-discovery-server-1.0.1" AUTO_CLEAN)
    file(INSTALL "${CURRENT_PACKAGES_DIR}/tools/${PORT}/fast-discovery-server-1.0.1.exe"
        DESTINATION "${CURRENT_PACKAGES_DIR}/tools/${PORT}"
        RENAME "fast-discovery-server.exe"
    )

    foreach(TOOL "fastdds.bat" "ros-discovery.bat")
        file(INSTALL "${CURRENT_PACKAGES_DIR}/bin/${TOOL}" DESTINATION "${CURRENT_PACKAGES_DIR}/tools/${PORT}")
        file(REMOVE "${CURRENT_PACKAGES_DIR}/bin/${TOOL}")
    endforeach()

    foreach(TOOL "fast-discovery-server.exe" "fast-discovery-serverd-1.0.1.exe" "fastdds.bat" "ros-discovery.bat")
        file(REMOVE "${CURRENT_PACKAGES_DIR}/bin/${TOOL}")
        if(EXISTS "${CURRENT_PACKAGES_DIR}/debug/bin/${TOOL}")
            file(REMOVE "${CURRENT_PACKAGES_DIR}/debug/bin/${TOOL}")
        endif()
    endforeach()

    # adjust paths in batch files
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/tools/${PORT}/fastdds.bat" "%dir%\\..\\tools\\fastdds\\fastdds.py" "%dir%\\..\\fastdds\\fastdds.py")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/tools/${PORT}/ros-discovery.bat" "%dir%\\..\\tools\\fastdds\\fastdds.py" "%dir%\\..\\fastdds\\fastdds.py")

elseif(VCPKG_TARGET_IS_LINUX)
    # copy tools from "bin" to "tools" folder
    foreach(TOOL "fast-discovery-server-1.0.1" "fast-discovery-server" "fastdds" "ros-discovery")
        file(INSTALL "${CURRENT_PACKAGES_DIR}/bin/${TOOL}" DESTINATION "${CURRENT_PACKAGES_DIR}/tools/${PORT}")
        file(REMOVE "${CURRENT_PACKAGES_DIR}/bin/${TOOL}")
    endforeach()

    # replace symlink by a copy because symlinks do not work well together with vcpkg binary caching
    file(REMOVE "${CURRENT_PACKAGES_DIR}/tools/${PORT}/fast-discovery-server")
    file(INSTALL "${CURRENT_PACKAGES_DIR}/tools/${PORT}/fast-discovery-server-1.0.1" DESTINATION "${CURRENT_PACKAGES_DIR}/tools/${PORT}" RENAME "fast-discovery-server")

    # remove tools from debug builds
    foreach(TOOL "fast-discovery-serverd-1.0.1" "fast-discovery-server" "fastdds" "ros-discovery")
        file(REMOVE "${CURRENT_PACKAGES_DIR}/debug/bin/${TOOL}")
    endforeach()

    # adjust paths in batch files
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/tools/${PORT}/fastdds" "$dir/../tools/fastdds/fastdds.py" "$dir/../fastdds/fastdds.py")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/tools/${PORT}/ros-discovery" "$dir/../tools/fastdds/fastdds.py" "$dir/../fastdds/fastdds.py")
endif()

vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/tools/fastdds/discovery/parser.py" "tool_path / '../../../bin'" "tool_path / '../../${PORT}'")

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
if(VCPKG_LIBRARY_LINKAGE STREQUAL "static" OR NOT VCPKG_TARGET_IS_WINDOWS)
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/bin")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/bin")
endif()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/tools")

vcpkg_install_copyright(
    FILE_LIST
        "${SOURCE_PATH}/LICENSE"
        "${SOURCE_PATH}/thirdparty/boost/LICENSE.TXT"
        "${SOURCE_PATH}/thirdparty/filewatch/LICENSE"
        "${SOURCE_PATH}/thirdparty/optionparser/optionparser.hpp"
        "${SOURCE_PATH}/thirdparty/optionparser/optionparser/optionparser.h"
        "${SOURCE_PATH}/thirdparty/taocpp-pegtl/pegtl.hpp"
        "${SOURCE_PATH}/src/cpp/rtps/persistence/sqlite3.h"
)
