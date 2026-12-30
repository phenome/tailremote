set(TAILCAT_HELPER "" CACHE FILEPATH "Program from tailcat/build.sh for Windows; without it there is no Tail Assist")

# A program with everything it unpacks inside. The notices are where tailcat/build.sh leaves them.
function(tv_add_assist target helper)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(TV_PAYLOAD "${CMAKE_CURRENT_BINARY_DIR}/${target}.trl1")
  file(CONFIGURE OUTPUT "${target}.rc" CONTENT "201 RCDATA \"${TV_PAYLOAD}\"\n")
  file(GLOB_RECURSE web CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../web/*")
  set(licences "${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE" ${ARGN})
  add_custom_command(OUTPUT "${TV_PAYLOAD}"
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/assist/pack.py"
      "${TV_PAYLOAD}" "${helper}" "${CMAKE_CURRENT_SOURCE_DIR}/../web" ${licences}
    DEPENDS assist/pack.py "${helper}" ${web} ${licences})
  set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/${target}.rc" PROPERTIES OBJECT_DEPENDS "${TV_PAYLOAD}")
  target_sources(${target} PRIVATE "${TV_PAYLOAD}" "${CMAKE_CURRENT_BINARY_DIR}/${target}.rc"
    assist/AssistHost.cpp host/Tailcat.cpp installer/LzmaBcj.c installer/TarUnpack.c)
  target_include_directories(${target} PRIVATE assist installer)
  target_link_libraries(${target} PRIVATE host)
endfunction()

if(TAILCAT_HELPER)
  get_filename_component(helper_dir "${TAILCAT_HELPER}" DIRECTORY)
  add_executable(TailRemote.Assist WIN32 assist/AssistWindow.cpp panel/app.manifest assist/Icon.rc)
  tv_add_assist(TailRemote.Assist "${TAILCAT_HELPER}" "${helper_dir}/viewer/THIRD_PARTY_LICENSES.md")
  tv_add_version_rc(TailRemote.Assist "Tail Assist" "Tail Assist" "Tail-Assist.exe" "Tail Assist")
  target_link_libraries(TailRemote.Assist PRIVATE comctl32 dwmapi uxtheme delayimp)
  # Imports come only from System32. These would still bring others from the program's folder, so they wait for wWinMain.
  target_link_options(TailRemote.Assist PRIVATE /DEPENDENTLOADFLAG:0x800
    /DELAYLOAD:avrt.dll /DELAYLOAD:d3d11.dll /DELAYLOAD:dxgi.dll /DELAYLOAD:mfplat.dll
    /DELAYLOAD:uiautomationcore.dll /DELAYLOAD:winhttp.dll /DELAYLOAD:wtsapi32.dll)
  set_target_properties(TailRemote.Assist PROPERTIES OUTPUT_NAME "Tail-Assist")
endif()

if(TAILREMOTE_BUILD_TESTS)
  add_executable(fake_tailcat tests/fake_tailcat.c)
  add_executable(test_assist_host tests/test_assist_host.cpp)
  tv_add_assist(test_assist_host "$<TARGET_FILE:fake_tailcat>")
  add_test(NAME test_assist_host COMMAND test_assist_host)
endif()
