# vcpkg triplet for Windows: static libraries with the static CRT (/MT), built with the MSVC 14.44
# (v143) toolset like the rest of the project. vcpkg's own x64-windows-static takes the newest
# toolset installed, whatever scripts/build-windows.cmd picked.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_PLATFORM_TOOLSET v143)
set(VCPKG_PLATFORM_TOOLSET_VERSION 14.44)
