cmake_minimum_required(VERSION 3.24)

# 单独复制程序，确保没有读写开发目录中的真实配置。失败时保留独立夹具供排查。
string(RANDOM LENGTH 16 nonce)
set(root "${CMAKE_CURRENT_BINARY_DIR}/data-dir-${nonce}")
if(EXISTS "${root}" OR IS_SYMLINK "${root}")
  message(FATAL_ERROR "Test directory already exists")
endif()
set(install "${root}/app")
set(data "${root}/用户 数据")
set(rom "${install}/game/rom")
file(MAKE_DIRECTORY "${rom}" "${data}")
get_filename_component(name "${PLAYER}" NAME)
file(COPY "${PLAYER}" DESTINATION "${install}")
file(WRITE "${rom}/pv_db.txt" "pv_004.song_name=Fixture\n")
set(config [=[{"romPath":"game"}]=])
file(WRITE "${data}/preferences.json" "${config}")

function(run_probe expected directory)
  execute_process(
    COMMAND "${install}/${name}" --probe --no-mods --data-dir "${directory}" ${ARGN}
    WORKING_DIRECTORY "${root}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
  if(NOT result STREQUAL "${expected}" OR
     (expected EQUAL 0 AND NOT output MATCHES "PV004 Fixture") OR
     (expected EQUAL 1 AND NOT error MATCHES "outside the ROM"))
    message(FATAL_ERROR "Unexpected probe result ${result} in ${root}: ${output} ${error}")
  endif()
endfunction()

# 配置中的相对路径从程序目录解析，命令行相对路径从工作目录解析。
run_probe(0 "用户 数据")
if(NOT IS_DIRECTORY "${data}/checks")
  message(FATAL_ERROR "Default reports did not use the data directory")
endif()
run_probe(0 "second" --rom app/game --output reports)
run_probe(1 "app/game/rom/private" --rom app/game --output reports)
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
  # 在临时 HOME 下模拟无 --data-dir 的启动，不能接触真实用户的偏好。
  set(home "${root}/用户 目录")
  set(default_data "${home}/Library/Application Support/AnyDIVA")
  file(MAKE_DIRECTORY "${default_data}")
  file(WRITE "${default_data}/preferences.json" "${config}")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "HOME=${home}" "${install}/${name}" --probe --no-mods
    WORKING_DIRECTORY "${root}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
  if(NOT result STREQUAL "0" OR NOT output MATCHES "PV004 Fixture" OR
     NOT IS_DIRECTORY "${default_data}/checks")
    message(FATAL_ERROR "macOS default data directory failed: ${result} ${output} ${error}")
  endif()
endif()
file(READ "${data}/preferences.json" actual)
file(GLOB_RECURSE files RELATIVE "${install}" "${install}/*")
list(REMOVE_ITEM files "${name}" "game/rom/pv_db.txt")
if(files OR NOT actual STREQUAL config OR EXISTS "${root}/second" OR
   NOT IS_DIRECTORY "${root}/reports" OR EXISTS "${rom}/private" OR
   EXISTS "${install}/checks")
  message(FATAL_ERROR "Unexpected writes during isolated probe in ${root}")
endif()
file(REMOVE_RECURSE "${root}")
