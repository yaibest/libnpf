add_subdirectory(unit)
add_subdirectory(fuzz)
add_subdirectory(api)

if(TARGET npf_shared AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_test(NAME exports COMMAND sh ${NPF_LIB_DIR}/scripts/exports-check.sh
           $<TARGET_FILE:npf_shared> ${NPF_LIB_DIR}/src/api/npf.def)
endif()

# ycode: the path manager's unit tests (unit/test_path_health.c, unit/test_path_decide.c: the UDP relay's health and the
# path decisions of ycode's patches), on their own: ycode's tools/fuzz.sh runs them before libnpf's fuzzer
add_executable(npf_path_tests path_tests.c unit/test_path_health.c unit/test_path_decide.c)
target_link_libraries(npf_path_tests PRIVATE npf_common)
target_include_directories(npf_path_tests PRIVATE ${NPF_LIB_INTERNAL_DIRS})
npf_target_options(npf_path_tests)
