# AgentPebble desktop simulator: builds the same pebble_app sources and lv_conf.h as the firmware.
#
#   cmake -S sim -B sim/build -G Ninja && cmake --build sim/build
#   ctest --test-dir sim/build
#
# LVGL and cJSON are fetched at pinned tags into the build tree (never vendored into the repo).
# SDL2 comes from the system (macOS: brew install sdl2).
cmake_minimum_required(VERSION 3.20)
project(agentpebble_sim C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(PEBBLE_APP_DIR "${REPO_ROOT}/firmware/components/pebble_app")
set(LV_CONF_FILE "${REPO_ROOT}/firmware/config/lv_conf.h")

set(PEBBLE_LVGL_TAG "v9.5.0" CACHE STRING "LVGL tag; keep equal to the firmware's lvgl/lvgl version")
set(PEBBLE_CJSON_TAG "v1.7.19" CACHE STRING "cJSON tag; matches ESP-IDF 5.5's json component")

include(FetchContent)
# SOURCE_SUBDIR points at a non-existent directory so FetchContent only downloads;
# we compile the sources ourselves with our own flags and config.
FetchContent_Declare(lvgl
    GIT_REPOSITORY https://github.com/lvgl/lvgl.git
    GIT_TAG ${PEBBLE_LVGL_TAG}
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR _download_only_)
FetchContent_Declare(cjson
    GIT_REPOSITORY https://github.com/DaveGamble/cJSON.git
    GIT_TAG ${PEBBLE_CJSON_TAG}
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR _download_only_)
FetchContent_MakeAvailable(lvgl cjson)

find_package(SDL2 REQUIRED)

# ---- LVGL -----------------------------------------------------------------------------------
file(GLOB_RECURSE LVGL_SRCS CONFIGURE_DEPENDS "${lvgl_SOURCE_DIR}/src/*.c")
add_library(lvgl STATIC ${LVGL_SRCS})
target_include_directories(lvgl PUBLIC "${lvgl_SOURCE_DIR}")
target_include_directories(lvgl SYSTEM PUBLIC ${SDL2_INCLUDE_DIRS} "${SDL2_INCLUDE_DIRS}/..")
target_compile_definitions(lvgl PUBLIC LV_CONF_PATH="${LV_CONF_FILE}" PEBBLE_SIM_SDL=1)
target_compile_options(lvgl PRIVATE -w)
target_link_libraries(lvgl PUBLIC ${SDL2_LIBRARIES} m)
if(TARGET SDL2::SDL2)
    target_link_libraries(lvgl PUBLIC SDL2::SDL2)
endif()

# ---- cJSON ----------------------------------------------------------------------------------
add_library(cjson STATIC "${cjson_SOURCE_DIR}/cJSON.c")
target_include_directories(cjson PUBLIC "${cjson_SOURCE_DIR}")
target_compile_options(cjson PRIVATE -w)

# ---- app core (same sources as the ESP-IDF component) ----------------------------------------
set(PEBBLE_WARNINGS -Wall -Wextra -Werror -Wno-unused-parameter -Wshadow -Wformat=2 -Wno-format-nonliteral)

file(GLOB PEBBLE_APP_SRCS CONFIGURE_DEPENDS "${PEBBLE_APP_DIR}/src/*.c")
add_library(pebble_app STATIC ${PEBBLE_APP_SRCS})
target_include_directories(pebble_app PUBLIC "${PEBBLE_APP_DIR}/include" "${PEBBLE_APP_DIR}/src")
target_link_libraries(pebble_app PUBLIC lvgl cjson)
target_compile_options(pebble_app PRIVATE ${PEBBLE_WARNINGS})

# Model + protocol only (no LVGL objects), for fast unit tests with sanitizers.
add_library(pebble_model STATIC
    "${PEBBLE_APP_DIR}/src/pa_model.c"
    "${PEBBLE_APP_DIR}/src/pa_proto.c"
    "${PEBBLE_APP_DIR}/src/pa_util.c")
target_include_directories(pebble_model PUBLIC "${PEBBLE_APP_DIR}/include" "${PEBBLE_APP_DIR}/src")
target_link_libraries(pebble_model PUBLIC cjson)
target_compile_options(pebble_model PRIVATE ${PEBBLE_WARNINGS})

# ---- simulator executables -------------------------------------------------------------------
add_library(pebble_simcore STATIC src/hal_sim.c src/scenario.c src/png_util.c)
target_include_directories(pebble_simcore PUBLIC src)
target_link_libraries(pebble_simcore PUBLIC pebble_app)
target_compile_options(pebble_simcore PRIVATE ${PEBBLE_WARNINGS})

add_executable(pebble_sim src/main_sdl.c)
target_link_libraries(pebble_sim PRIVATE pebble_simcore)
target_compile_options(pebble_sim PRIVATE ${PEBBLE_WARNINGS})

add_executable(pebble_shot src/main_shot.c)
target_link_libraries(pebble_shot PRIVATE pebble_simcore)
target_compile_options(pebble_shot PRIVATE ${PEBBLE_WARNINGS})
target_compile_definitions(pebble_shot PRIVATE PEBBLE_REPO_ROOT="${REPO_ROOT}")

# ---- tests ------------------------------------------------------------------------------------
enable_testing()

option(PEBBLE_SANITIZE "Build the model tests with ASan/UBSan" ON)
add_executable(test_model tests/test_model.c)
target_link_libraries(test_model PRIVATE pebble_model)
target_compile_options(test_model PRIVATE ${PEBBLE_WARNINGS})
target_compile_definitions(test_model PRIVATE PEBBLE_REPO_ROOT="${REPO_ROOT}")
if(PEBBLE_SANITIZE)
    # Sanitize the model/protocol code under test (and cJSON) via a dedicated build of the sources.
    add_library(pebble_model_san STATIC
        "${PEBBLE_APP_DIR}/src/pa_model.c"
        "${PEBBLE_APP_DIR}/src/pa_proto.c"
        "${PEBBLE_APP_DIR}/src/pa_util.c"
        "${cjson_SOURCE_DIR}/cJSON.c")
    target_include_directories(pebble_model_san PUBLIC "${PEBBLE_APP_DIR}/include" "${PEBBLE_APP_DIR}/src"
        "${cjson_SOURCE_DIR}")
    target_compile_options(pebble_model_san PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_compile_options(pebble_model_san PRIVATE -w) # warnings are enforced on pebble_model
    add_executable(test_model_san tests/test_model.c)
    target_link_libraries(test_model_san PRIVATE pebble_model_san)
    target_compile_definitions(test_model_san PRIVATE PEBBLE_REPO_ROOT="${REPO_ROOT}")
    target_compile_options(test_model_san PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(test_model_san PRIVATE -fsanitize=address,undefined)
    add_test(NAME model_sanitized COMMAND test_model_san)
endif()
add_test(NAME model COMMAND test_model)

# App-level behaviour (settings, quiet hours, ambient, respond, crash, subagents) on the real UI.
add_executable(test_ui tests/test_ui.c)
target_link_libraries(test_ui PRIVATE pebble_simcore)
target_compile_options(test_ui PRIVATE ${PEBBLE_WARNINGS})
add_test(NAME ui COMMAND test_ui)

# Golden screenshots: render every entry of shots.txt and compare with sim/ref/<board>/<name>.png.
add_test(NAME screenshots
    COMMAND pebble_shot --shots "${CMAKE_CURRENT_SOURCE_DIR}/shots.txt" --check)
set_tests_properties(screenshots PROPERTIES WORKING_DIRECTORY "${REPO_ROOT}")
# Every fixture must replay cleanly (no malformed frames) on both boards.
add_test(NAME fixtures COMMAND pebble_shot --lint-fixtures "${REPO_ROOT}/protocol/fixtures")

# Transport v2 device record rules (pebble_enroll.c) and HTTP MACs (pebble_http_auth.c) against the vectors shared with the bridge
# (protocol/vectors/http-v2.json). Needs mbedTLS 3 on the host (macOS: brew install mbedtls@3).
find_path(PEBBLE_MBEDTLS_INC mbedtls/md.h HINTS /opt/homebrew/opt/mbedtls@3/include /usr/local/opt/mbedtls@3/include)
find_library(PEBBLE_MBEDCRYPTO mbedcrypto HINTS /opt/homebrew/opt/mbedtls@3/lib /usr/local/opt/mbedtls@3/lib)
if(PEBBLE_MBEDTLS_INC AND PEBBLE_MBEDCRYPTO)
    add_executable(test_http_auth tests/test_http_auth.c "${REPO_ROOT}/firmware/main/pebble_http_auth.c")
    target_include_directories(test_http_auth PRIVATE "${REPO_ROOT}/firmware/main" "${PEBBLE_MBEDTLS_INC}")
    target_link_libraries(test_http_auth PRIVATE cjson "${PEBBLE_MBEDCRYPTO}")
    target_compile_options(test_http_auth PRIVATE ${PEBBLE_WARNINGS})
    target_compile_definitions(test_http_auth PRIVATE PEBBLE_REPO_ROOT="${REPO_ROOT}")
    add_test(NAME http_auth COMMAND test_http_auth)
    add_executable(test_enroll tests/test_enroll.c "${REPO_ROOT}/firmware/main/pebble_enroll.c"
        "${REPO_ROOT}/firmware/main/pebble_http_auth.c")
    target_include_directories(test_enroll PRIVATE "${REPO_ROOT}/firmware/main" "${PEBBLE_MBEDTLS_INC}")
    target_link_libraries(test_enroll PRIVATE cjson "${PEBBLE_MBEDCRYPTO}" m)
    target_compile_options(test_enroll PRIVATE ${PEBBLE_WARNINGS})
    add_test(NAME enroll COMMAND test_enroll)
else()
    message(WARNING "mbedTLS 3 not found: skipping the http_auth vector test")
endif()

add_executable(test_routes tests/test_routes.c)
target_include_directories(test_routes PRIVATE "${REPO_ROOT}/firmware/main")
target_compile_options(test_routes PRIVATE ${PEBBLE_WARNINGS})
add_test(NAME bridge_routes COMMAND test_routes)
