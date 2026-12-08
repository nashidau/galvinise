

add_library(galvinise galv.c diskslurp.c blam_buf.c blam_direct.c blam_writev.c modules/css/colours.c)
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
