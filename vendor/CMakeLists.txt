#-*- vi: set et ft=cmake ts=2 sts=2 sw=2 fenc=utf-8            :vi -*-┐
#─────────────────────────────────────────────────────────────────────┘
add_subdirectory(isocline)
add_subdirectory(argtable3)

set_target_properties(argtable3 isocline
  PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS YES
    C_VISIBILITY_PRESET hidden
    LINKER_LANGUAGE C)

add_library(c_opts INTERFACE)
target_compile_options(c_opts
  INTERFACE
    -fno-exceptions
    -fno-unwind-tables
    -fno-asynchronous-unwind-tables
    -fno-stack-protector
# Nrootconauto here,RISCV doesnt have these. I dont want to polute things too much so I will comment them out
#    -mno-shstk
#    -mno-red-zone
  )
# -fcf-protection is an x86 CET option and MCST LCC rejects it on e2k.
if (NOT ARCH STREQUAL "e2k")
  target_compile_options(c_opts INTERFACE -fcf-protection=none)
endif ()

if (ARCH STREQUAL x86_64)
  list(APPEND c_opts -mno-plt -mno-red-zone)
endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "OpenBSD")
  list(APPEND c_opts -fno-ret-protector)
endif ()

# IPO comes from the global AIWN_LTO policy; do not override it per target.

target_link_libraries(argtable3 PRIVATE c_opts)
target_link_libraries(isocline  PRIVATE c_opts)

target_link_libraries(${PROJECT_NAME} PRIVATE argtable3 isocline)
