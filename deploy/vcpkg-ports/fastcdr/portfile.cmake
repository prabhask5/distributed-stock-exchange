# The vcpkg port of Fast CDR, moved on to 2.3.8 (the release Fast DDS 3.6.3 pairs with), with
# one more patch (docs/architecture/messaging.md): encapsulation-padding-check.patch rejects more
# end-of-message padding than the message holds, which put the end of the buffer before the
# read position and turned every later bounds check off.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO eProsima/Fast-CDR
    REF "v${VERSION}"
    SHA512 61ecf4ac95f442ab6a90bdce5454bac498732f9a033c7ff05a2f805dca1bf00eb967d85db2e907565e7f0ecd310561f5095e6892bef38bbb79e4b1d8c1e10566
    HEAD_REF master
    PATCHES
        pdb-file.patch
        encapsulation-padding-check.patch
)

vcpkg_cmake_configure(
    SOURCE_PATH ${SOURCE_PATH})

vcpkg_cmake_install()

vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/fastcdr)

vcpkg_copy_pdbs()

file(REMOVE_RECURSE ${CURRENT_PACKAGES_DIR}/debug/include ${CURRENT_PACKAGES_DIR}/lib/fastcdr ${CURRENT_PACKAGES_DIR}/debug/lib/fastcdr)
file(REMOVE_RECURSE ${CURRENT_PACKAGES_DIR}/debug/share)

if(VCPKG_LIBRARY_LINKAGE STREQUAL "dynamic")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/fastcdr/eProsima_auto_link.h" "(defined(_DLL) || defined(_RTLDLL)) && defined(EPROSIMA_DYN_LINK)" "1")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/fastcdr/fastcdr_dll.h" "defined(FASTCDR_DYN_LINK)" "1")
endif()

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
