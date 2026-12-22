

add_library(galvinise galv.c diskslurp.c blam_buf.c blam_direct.c blam_null.c blam_writev.c modules/css/colours.c)
list(APPEND EXTRA_LIBS galvinise)



add_executable(galv main.c)
target_link_libraries(galv PUBLIC galvinise ${TALLOC_LDFLAGS} ${CHECK_LDFLAGS} ${LUA_LDFLAGS})


target_link_libraries(galvinise ${TALLOC_LIBRARIES} ${CHECK_LIBRARIES} ${LUA_LIBRARIES})
target_include_directories(galvinise PUBLIC ${TALLOC_INCLUDE_DIRS} ${CHECK_INCLUDE_DIRS} ${LUA_INCLUDE_DIRS})
target_compile_options(galvinise PUBLIC ${TALLOC_CFLAGS_OTHERS} ${CHECK_CFLAGS_OTHERS} ${LUA_CFLAGS_OTHERS})

if(CHECK_FOUND)
	add_executable(check check.c galv_check.c blam_check.c)
	target_link_libraries(check PRIVATE galvinise ${CHECK_LDFLAGS} ${TALLOC_LDFLAGS} ${LUA_LDFLAGS} m)
	# The golden tests chdir("../tests"), so run from src/.
	add_test(NAME check COMMAND check WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()

# Lua errors in templates must report the template file and line.
set(ERRDIR ${PROJECT_SOURCE_DIR}/tests)
foreach(t runtime syntax function include undefined brace)
	add_test(NAME error_${t}
		COMMAND galv -o /dev/null errors/${t}.gvz
		WORKING_DIRECTORY ${ERRDIR})
endforeach()
set_tests_properties(error_runtime PROPERTIES PASS_REGULAR_EXPRESSION
	"errors/runtime.gvz:2:1: Lua runtime error:.*errors/runtime.gvz:4: attempt to index a nil value.*>    4 \\|   return y.z")
set_tests_properties(error_syntax PROPERTIES PASS_REGULAR_EXPRESSION
	"errors/syntax.gvz:2:1: Lua syntax error:.*errors/syntax.gvz:2: unexpected symbol near '='")
set_tests_properties(error_function PROPERTIES PASS_REGULAR_EXPRESSION
	"errors/function.gvz:4:1: Lua runtime error:.*errors/function.gvz:2: attempt to index a nil value \\(local 't'\\)")
set_tests_properties(error_include PROPERTIES PASS_REGULAR_EXPRESSION
	"errors/runtime.gvz:4: attempt.*included from errors/include.gvz:2")
set_tests_properties(error_undefined PROPERTIES PASS_REGULAR_EXPRESSION
	"\"INVALID\" not defined on errors/undefined.gvz:3\n")
set_tests_properties(error_brace PROPERTIES PASS_REGULAR_EXPRESSION
	"errors/brace.gvz:2:8: unterminated '{' in Lua block")

# -M lists dependencies on stdout and writes no output; -MD writes the
# output and the rule to <outfile>.d.
set(DEPOUT ${CMAKE_CURRENT_BINARY_DIR}/deps-out)
add_test(NAME deps_M
	COMMAND galv -M test005.gvz test014.gvz
	WORKING_DIRECTORY ${ERRDIR})
set_tests_properties(deps_M PROPERTIES PASS_REGULAR_EXPRESSION
	"^test005: test005.gvz test004.gvz\ntest014: test014.gvz test014.include\n$")
# -MP adds an empty rule for each dependency; a file is listed only once.
add_test(NAME deps_MP
	COMMAND galv -M -MP test005.gvz test024.gvz
	WORKING_DIRECTORY ${ERRDIR})
set_tests_properties(deps_MP PROPERTIES PASS_REGULAR_EXPRESSION
	"^test005: test005.gvz test004.gvz\n\ntest004.gvz:\ntest024: test024.gvz ./test024.lua\n\n./test024.lua:\n$")
add_test(NAME deps_M_no_output
	COMMAND sh -c "rm -f '${DEPOUT}' && '$<TARGET_FILE:galv>' -M -o '${DEPOUT}' test005.gvz && test ! -e '${DEPOUT}'"
	WORKING_DIRECTORY ${ERRDIR})
add_test(NAME deps_MD
	COMMAND sh -c "rm -f '${DEPOUT}' '${DEPOUT}.d' && '$<TARGET_FILE:galv>' -MD -o '${DEPOUT}' test005.gvz && diff '${DEPOUT}' test005.expect && cat '${DEPOUT}.d'"
	WORKING_DIRECTORY ${ERRDIR})
set_tests_properties(deps_MD PROPERTIES PASS_REGULAR_EXPRESSION
	"deps-out: test005.gvz test004.gvz\n$")

# Each -o applies to the input file after it.
add_test(NAME output_each_file
	COMMAND sh -c "rm -f '${DEPOUT}' '${DEPOUT}2' && '$<TARGET_FILE:galv>' -o '${DEPOUT}' test001.gvz -o '${DEPOUT}2' test003.gvz && diff '${DEPOUT}' test001.expect && diff '${DEPOUT}2' test003.expect"
	WORKING_DIRECTORY ${ERRDIR})
add_test(NAME output_trailing
	COMMAND galv test001.gvz -o /dev/null
	WORKING_DIRECTORY ${ERRDIR})
set_tests_properties(output_trailing PROPERTIES WILL_FAIL TRUE)

# An output that cannot be created is an error, not a crash.
add_test(NAME output_no_dir
	COMMAND sh -c "'$<TARGET_FILE:galv>' -o no/such/dir/out test001.gvz; echo rc=$?"
	WORKING_DIRECTORY ${ERRDIR})
set_tests_properties(output_no_dir PROPERTIES PASS_REGULAR_EXPRESSION
	"no/such/dir/out: No such file or directory.*rc=1")
add_test(NAME input_missing
	COMMAND sh -c "rm -f '${DEPOUT}' && '$<TARGET_FILE:galv>' -o '${DEPOUT}' no-such-input.gvz; echo rc=$?; test -e '${DEPOUT}' && echo output-created"
	WORKING_DIRECTORY ${ERRDIR})
set_tests_properties(input_missing PROPERTIES PASS_REGULAR_EXPRESSION
	"Unable to open 'no-such-input.gvz': No such file or directory.*rc=1\n$")
