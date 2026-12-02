# optum-observe: the kernel observer (docs/plans/kernel-observer.md). Built only where its toolchain
# is: clang (for the eBPF programs), bpftool (the kernel's types and the skeleton), libbpf's headers.
find_program(OPTUM_CLANG clang)
find_program(OPTUM_BPFTOOL bpftool PATHS /usr/sbin /sbin)
find_path(OPTUM_LIBBPF_INCLUDE bpf/libbpf.h)
find_library(OPTUM_LIBBPF bpf)
find_library(OPTUM_LIBELF elf)
find_package(ZLIB)
if(NOT (OPTUM_CLANG AND OPTUM_BPFTOOL AND OPTUM_LIBBPF_INCLUDE AND OPTUM_LIBBPF AND OPTUM_LIBELF AND ZLIB_FOUND)
   OR NOT EXISTS /sys/kernel/btf/vmlinux)
  message(STATUS "optum-observe: not built (needs clang, bpftool, libbpf-dev, libelf-dev, zlib and a kernel with BTF)")
  return()
endif()
message(STATUS "optum-observe: built")

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})
add_custom_command(OUTPUT ${GEN}/vmlinux.h
  COMMAND ${OPTUM_BPFTOOL} btf dump file /sys/kernel/btf/vmlinux format c > ${GEN}/vmlinux.h
  COMMENT "the kernel's types (vmlinux.h), for CO-RE")
add_custom_command(OUTPUT ${GEN}/observe.bpf.o
  COMMAND ${OPTUM_CLANG} -g -O2 -target bpf -D__TARGET_ARCH_x86 -I${GEN} -I${OPTUM_LIBBPF_INCLUDE}
          -c ${CMAKE_CURRENT_SOURCE_DIR}/bpf/observe.bpf.c -o ${GEN}/observe.bpf.o
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bpf/observe.bpf.c ${GEN}/vmlinux.h
  COMMENT "the eBPF programs")
add_custom_command(OUTPUT ${GEN}/observe.skel.h
  COMMAND ${OPTUM_BPFTOOL} gen skeleton ${GEN}/observe.bpf.o > ${GEN}/observe.skel.h
  DEPENDS ${GEN}/observe.bpf.o
  COMMENT "the loader's skeleton")
# The made-by layer (bpf/made_by.bpf.c): loaded only with --made-by.
add_custom_command(OUTPUT ${GEN}/made_by.bpf.o
  COMMAND ${OPTUM_CLANG} -g -O2 -target bpf -D__TARGET_ARCH_x86 -I${GEN} -I${OPTUM_LIBBPF_INCLUDE}
          -I${CMAKE_CURRENT_SOURCE_DIR}/bpf -c ${CMAKE_CURRENT_SOURCE_DIR}/bpf/made_by.bpf.c -o ${GEN}/made_by.bpf.o
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bpf/made_by.bpf.c ${CMAKE_CURRENT_SOURCE_DIR}/bpf/made_by_config.h ${GEN}/vmlinux.h
  COMMENT "the made-by eBPF programs")
add_custom_command(OUTPUT ${GEN}/made_by.skel.h
  COMMAND ${OPTUM_BPFTOOL} gen skeleton ${GEN}/made_by.bpf.o name made_by_bpf > ${GEN}/made_by.skel.h
  DEPENDS ${GEN}/made_by.bpf.o
  COMMENT "the made-by loader's skeleton")
# The calls layer (bpf/calls.bpf.c): loaded only with --calls.
add_custom_command(OUTPUT ${GEN}/calls.bpf.o
  COMMAND ${OPTUM_CLANG} -g -O2 -target bpf -D__TARGET_ARCH_x86 -I${GEN} -I${OPTUM_LIBBPF_INCLUDE}
          -I${CMAKE_CURRENT_SOURCE_DIR}/bpf -c ${CMAKE_CURRENT_SOURCE_DIR}/bpf/calls.bpf.c -o ${GEN}/calls.bpf.o
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bpf/calls.bpf.c ${CMAKE_CURRENT_SOURCE_DIR}/bpf/calls_config.h ${GEN}/vmlinux.h
  COMMENT "the calls eBPF programs")
add_custom_command(OUTPUT ${GEN}/calls.skel.h
  COMMAND ${OPTUM_BPFTOOL} gen skeleton ${GEN}/calls.bpf.o name calls_bpf > ${GEN}/calls.skel.h
  DEPENDS ${GEN}/calls.bpf.o
  COMMENT "the calls loader's skeleton")
add_custom_target(optum_observe_bpf DEPENDS ${GEN}/observe.skel.h ${GEN}/made_by.skel.h ${GEN}/calls.skel.h)

# The core's ELF and DWARF readers name native frames (--native).
add_executable(optum-observe observe.cpp made_by.cpp calls.cpp ${PROJECT_SOURCE_DIR}/Core/src/elf.cpp ${PROJECT_SOURCE_DIR}/Core/src/dwarf.cpp)
target_include_directories(optum-observe PRIVATE ${PROJECT_SOURCE_DIR}/Core/include)
add_dependencies(optum-observe optum_observe_bpf)
target_include_directories(optum-observe PRIVATE ${GEN} ${OPTUM_LIBBPF_INCLUDE})
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
target_link_libraries(optum-observe PRIVATE nlohmann_json::nlohmann_json ${OPTUM_LIBBPF} ${OPTUM_LIBELF} ZLIB::ZLIB OpenSSL::Crypto)
target_compile_features(optum-observe PRIVATE cxx_std_20)
