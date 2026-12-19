# Original project build helper; SPDX-License-Identifier: GPL-3.0-or-later
file(READ "${INPUT}" ptx)
# PTX cannot contain our raw-string delimiter; reject instead of corrupting output.
string(FIND "${ptx}" ")TST_PTX\"" conflict)
if(NOT conflict EQUAL -1)
    message(FATAL_ERROR "PTX delimiter collision")
endif()
file(WRITE "${OUTPUT}" "// Generated from project CUDA source. Do not edit.\ninline constexpr char tst_cuda_ptx[] = R\"TST_PTX(${ptx})TST_PTX\";\n")
