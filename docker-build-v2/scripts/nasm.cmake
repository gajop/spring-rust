# The pinned images predate dav1d. Keep the assembler local to the build
# directory. The same decoder can also compile without SIMD when offline.
set(package "${OUT}/nasm.deb")
set(checksum c860caec653b865d5b83359452d97b11f1b3ba5b18b07cac554cf72550b3bfc9)
file(DOWNLOAD https://deb.debian.org/debian/pool/main/n/nasm/nasm_2.15.05-1_amd64.deb
     "${package}" TIMEOUT 30 TLS_VERIFY ON STATUS status)
list(GET status 0 code)
if(code EQUAL 0)
  file(SHA256 "${package}" hash)
  if(NOT hash STREQUAL checksum)
    message(FATAL_ERROR "Unexpected NASM package checksum")
  endif()
  execute_process(COMMAND dpkg-deb -x "${package}" "${OUT}/nasm" RESULT_VARIABLE code)
endif()
file(REMOVE "${package}")
if(NOT code EQUAL 0)
  message(WARNING "NASM unavailable, building portable dav1d")
endif()
