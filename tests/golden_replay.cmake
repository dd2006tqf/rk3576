# 空台图 golden replay：用 evaluation/selftest 的 manifest 跑一遍 iv_eval，
# 校验判定与理由与已提交的自检结果一致（REVIEW / empty，运行完整结束）。
# 调用方式：
#   cmake -DIV_EVAL=<iv_eval> -DIV_WORKDIR=<repo>/evaluation -DIV_OUT=<build>/test-output/golden-desk \
#         -P tests/golden_replay.cmake

if(NOT DEFINED IV_EVAL OR NOT DEFINED IV_WORKDIR OR NOT DEFINED IV_OUT)
    message(FATAL_ERROR "IV_EVAL / IV_WORKDIR / IV_OUT are required")
endif()

file(REMOVE_RECURSE "${IV_OUT}")
execute_process(
    COMMAND "${IV_EVAL}" --config config/station.json --input selftest/manifest.json --out "${IV_OUT}"
    WORKING_DIRECTORY "${IV_WORKDIR}"
    RESULT_VARIABLE rc
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "iv_eval exited with ${rc}\nstdout:\n${out}\nstderr:\n${err}")
endif()

file(READ "${IV_OUT}/run.json" run_json)
string(JSON run_complete GET "${run_json}" complete)
if(NOT run_complete STREQUAL "ON" AND NOT run_complete STREQUAL "true")
    message(FATAL_ERROR "run.json complete=${run_complete}\n${run_json}")
endif()

file(READ "${IV_OUT}/1/record.json" record_json)
string(JSON decision GET "${record_json}" decision)
string(JSON reason GET "${record_json}" reason)
if(NOT decision STREQUAL "REVIEW")
    message(FATAL_ERROR "golden replay decision=${decision}, expected REVIEW\n${record_json}")
endif()
if(NOT reason STREQUAL "empty")
    message(FATAL_ERROR "golden replay reason=${reason}, expected empty\n${record_json}")
endif()

message(STATUS "golden desk replay OK: decision=${decision} reason=${reason}")
