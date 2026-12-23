if (TARGET HuxerUI::huxerui_static)
    set(PUSH_TEST_FRAMEWORK HuxerUI::huxerui_static)
else ()
    set(PUSH_TEST_FRAMEWORK HuxerUI::huxerui)
endif ()

add_executable(push_contract_tests push_contract_test.cpp)
target_include_directories(push_contract_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(push_contract_tests PRIVATE HuxerUI::Push ${PUSH_TEST_FRAMEWORK})
if (NOT EMSCRIPTEN AND NOT IOS AND NOT ANDROID)
    add_test(NAME push_contract_tests COMMAND push_contract_tests)
endif ()

if (WIN32)
    add_executable(push_windows_tests push_windows_test.cpp)
    target_include_directories(push_windows_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(push_windows_tests PRIVATE HuxerUI::Push ${PUSH_TEST_FRAMEWORK})
    add_test(NAME push_windows_tests COMMAND push_windows_tests)
    set_tests_properties(push_windows_tests PROPERTIES TIMEOUT 30)
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(push_linux_tests push_linux_test.cpp)
    target_include_directories(push_linux_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(push_linux_tests PRIVATE HuxerUI::Push ${PUSH_TEST_FRAMEWORK})
    add_test(NAME push_linux_tests COMMAND push_linux_tests)
    set_tests_properties(push_linux_tests PROPERTIES TIMEOUT 30)
elseif (IOS)
    add_executable(push_ios_tests push_ios_test.mm)
    target_include_directories(push_ios_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_options(push_ios_tests PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
    target_link_libraries(push_ios_tests PRIVATE
            HuxerUI::Push
            ${PUSH_TEST_FRAMEWORK}
            "-framework Foundation"
            "-framework UIKit"
            "-framework UserNotifications")
elseif (APPLE)
    add_executable(push_macos_tests push_macos_test.mm)
    target_include_directories(push_macos_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_options(push_macos_tests PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
    target_link_libraries(push_macos_tests PRIVATE
            HuxerUI::Push
            ${PUSH_TEST_FRAMEWORK}
            "-framework AppKit"
            "-framework Foundation"
            "-framework UserNotifications")
    add_test(NAME push_macos_tests COMMAND push_macos_tests)
    set_tests_properties(push_macos_tests PROPERTIES TIMEOUT 30)
elseif (ANDROID)
    add_executable(push_android_tests push_android_test.cpp)
    target_include_directories(push_android_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(push_android_tests PRIVATE HuxerUI::Push ${PUSH_TEST_FRAMEWORK})
elseif (EMSCRIPTEN)
    add_executable(push_web_tests push_web_test.cpp)
    target_include_directories(push_web_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(push_web_tests PRIVATE HuxerUI::Push ${PUSH_TEST_FRAMEWORK} "-sENVIRONMENT=web,node")
    target_link_options(push_web_tests PRIVATE
            "-sEXPORTED_FUNCTIONS=['_huxerui_push_run_web_tests','_huxerui_web_push_register_success','_huxerui_web_push_register_error','_huxerui_web_push_unregister_done','_huxerui_web_push_on_message','_huxerui_web_push_on_open','_malloc','_free']"
            "-sEXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8','lengthBytesUTF8']")
    set_target_properties(push_web_tests PROPERTIES SUFFIX ".mjs")

    find_program(PUSH_NODE_EXECUTABLE node)
    if (PUSH_NODE_EXECUTABLE)
        add_test(NAME push_web_tests
                COMMAND "${PUSH_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_web_tests.mjs"
                "$<TARGET_FILE:push_web_tests>")
        set_tests_properties(push_web_tests PROPERTIES TIMEOUT 30)
    endif ()
endif ()
