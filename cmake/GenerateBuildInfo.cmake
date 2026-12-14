# ビルド ID(版 + git の短いハッシュ + dirty)を求め、BuildInfo.cpp と構成ごとの BuildInfo.<構成>.json を書く。
# Library/Core/CMakeLists.txt から cmake -P で毎ビルド走る(設定時にも 1 回走る)。
# どちらのファイルも中身が変わったときだけ書き換えるので、変わらなければ再コンパイル・再リンクは起きない。
# ビルドの時刻は入れない(同じソース・同じ構成からは同じ中身になる)。
# 構成名は BuildInfo.cpp に書かない(構成を切り替えるたびに書き換わらないように)。.cpp はマクロ
# NORVES_BUILD_CONFIG_NAME から取り、マクロは Library/Core/CMakeLists.txt がソース単位の定義で渡す。
#
# 入力(-D で渡す):
#   NORVES_SOURCE_DIR      git を走らせる場所(リポジトリの根)
#   NORVES_GIT_EXECUTABLE  git の実行ファイル(空か NOTFOUND なら git の無い環境として扱う)
#   NORVES_VERSION         版(ルートの project(NorvesLib VERSION ...))
#   NORVES_BUILD_CONFIG    構成名(空なら JSON は書かない。設定時の 1 回目)
#   NORVES_OUTPUT_DIR      出力先(${CMAKE_BINARY_DIR}/generated/Diagnostics)

cmake_minimum_required(VERSION 3.14)

foreach(_norves_required NORVES_SOURCE_DIR NORVES_VERSION NORVES_OUTPUT_DIR)
    if("${${_norves_required}}" STREQUAL "")
        message(FATAL_ERROR "GenerateBuildInfo.cmake: ${_norves_required} が渡されていない")
    endif()
endforeach()

# C の文字列と JSON の文字列に埋め込めるよう、バックスラッシュと二重引用符を逃がす
function(norves_escape_string out_var value)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    set(${out_var} "${value}" PARENT_SCOPE)
endfunction()

# 今の中身と違うときだけ書く(更新時刻を変えず、再コンパイル・再リンクを起こさないため)
function(norves_write_if_changed path content)
    if(EXISTS "${path}")
        file(READ "${path}" _norves_old_content)
        if("${_norves_old_content}" STREQUAL "${content}")
            return()
        endif()
    endif()
    file(WRITE "${path}" "${content}")
endfunction()

set(_norves_git_hash "nogit")
set(_norves_git_dirty FALSE)
set(_norves_git_time "")

if(NORVES_GIT_EXECUTABLE)
    execute_process(
        COMMAND "${NORVES_GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${NORVES_SOURCE_DIR}"
        RESULT_VARIABLE _norves_rev_result
        OUTPUT_VARIABLE _norves_rev_output
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if("${_norves_rev_result}" STREQUAL "0" AND NOT "${_norves_rev_output}" STREQUAL "")
        set(_norves_git_hash "${_norves_rev_output}")

        # 作業ツリーの状態が分からないときは dirty として扱う(きれいなビルドと取り違えないため)
        execute_process(
            COMMAND "${NORVES_GIT_EXECUTABLE}" status --porcelain
            WORKING_DIRECTORY "${NORVES_SOURCE_DIR}"
            RESULT_VARIABLE _norves_status_result
            OUTPUT_VARIABLE _norves_status_output
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT "${_norves_status_result}" STREQUAL "0" OR NOT "${_norves_status_output}" STREQUAL "")
            set(_norves_git_dirty TRUE)
        endif()

        execute_process(
            COMMAND "${NORVES_GIT_EXECUTABLE}" log -1 --format=%cI HEAD
            WORKING_DIRECTORY "${NORVES_SOURCE_DIR}"
            RESULT_VARIABLE _norves_log_result
            OUTPUT_VARIABLE _norves_log_output
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if("${_norves_log_result}" STREQUAL "0")
            set(_norves_git_time "${_norves_log_output}")
        endif()
    endif()
endif()

set(_norves_build_id "${NORVES_VERSION}+${_norves_git_hash}")
if(_norves_git_dirty)
    string(APPEND _norves_build_id ".dirty")
    set(NORVES_BUILD_INFO_DIRTY_CPP "true")
    set(NORVES_BUILD_INFO_DIRTY_JSON "true")
else()
    set(NORVES_BUILD_INFO_DIRTY_CPP "false")
    set(NORVES_BUILD_INFO_DIRTY_JSON "false")
endif()

norves_escape_string(NORVES_BUILD_INFO_ID "${_norves_build_id}")
norves_escape_string(NORVES_BUILD_INFO_VERSION "${NORVES_VERSION}")
norves_escape_string(NORVES_BUILD_INFO_GIT_HASH "${_norves_git_hash}")
norves_escape_string(NORVES_BUILD_INFO_GIT_TIME "${_norves_git_time}")
norves_escape_string(NORVES_BUILD_INFO_CONFIG "${NORVES_BUILD_CONFIG}")

file(MAKE_DIRECTORY "${NORVES_OUTPUT_DIR}")

# 生成する .cpp は ASCII だけにする。
# NorvesBuildIdMarker は exe に残すビルド ID の印。Scripts/ArchiveReleaseSymbols.ps1 が exe から読み、控えの JSON と照合する
# (控えだけ新しく、exe は前のビルドのままという組を拒むため)。参照するコードの無い Release でも exe に残るよう、
# Library/Core/CMakeLists.txt が Core を使うリンクに /INCLUDE で記号を足す。
string(CONFIGURE [=[
#include "Diagnostics/BuildInfo.h"

#ifndef NORVES_BUILD_CONFIG_NAME
#define NORVES_BUILD_CONFIG_NAME ""
#endif

extern "C" const char NorvesBuildIdMarker[] = "NORVES_BUILD_ID=@NORVES_BUILD_INFO_ID@";

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        constexpr BuildInfo GBuildInfo{
            "@NORVES_BUILD_INFO_VERSION@",
            "@NORVES_BUILD_INFO_GIT_HASH@",
            @NORVES_BUILD_INFO_DIRTY_CPP@,
            "@NORVES_BUILD_INFO_GIT_TIME@",
            NORVES_BUILD_CONFIG_NAME,
        };
    }

    const BuildInfo& GetBuildInfo()
    {
        return GBuildInfo;
    }

    const char* GetBuildIdString()
    {
        return NorvesBuildIdMarker + (sizeof("NORVES_BUILD_ID=") - 1);
    }
}
]=] _norves_cpp_content @ONLY)
norves_write_if_changed("${NORVES_OUTPUT_DIR}/BuildInfo.cpp" "${_norves_cpp_content}")

# 構成ごとの控え(Scripts/ArchiveReleaseSymbols.ps1 が読む)。設定時の 1 回目は構成名が無いので書かない
if(NOT "${NORVES_BUILD_CONFIG}" STREQUAL "")
    string(CONFIGURE [=[
{
  "buildId": "@NORVES_BUILD_INFO_ID@",
  "version": "@NORVES_BUILD_INFO_VERSION@",
  "gitHash": "@NORVES_BUILD_INFO_GIT_HASH@",
  "dirty": @NORVES_BUILD_INFO_DIRTY_JSON@,
  "gitTime": "@NORVES_BUILD_INFO_GIT_TIME@",
  "config": "@NORVES_BUILD_INFO_CONFIG@"
}
]=] _norves_json_content @ONLY)
    norves_write_if_changed("${NORVES_OUTPUT_DIR}/BuildInfo.${NORVES_BUILD_CONFIG}.json" "${_norves_json_content}")
endif()
