# Fails unless the call to touch() and its prefetcht0 are both in the assembly.
# Variables: CXX (compiler), SRC (prefetch.cpp), INC (include directory).
execute_process(
    COMMAND ${CXX} -std=c++23 -O2 -S -o - -I${INC} ${SRC}
    OUTPUT_VARIABLE asm
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "compiling ${SRC} failed")
endif()
if(NOT asm MATCHES "prefetcht0")
    message(FATAL_ERROR "no prefetcht0 in the assembly of ${SRC}")
endif()
if(NOT asm MATCHES "call[^\n]*touch")
    message(FATAL_ERROR "the call to touch() was removed in ${SRC}")
endif()
