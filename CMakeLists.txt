cmake_minimum_required(VERSION 3.16)

set(IDF_TARGET "esp32s3")

if(NOT DEFINED OKOU_API_ORIGIN)
    set(OKOU_API_ORIGIN "https://api.okou.ai")
endif()
if(NOT DEFINED OKOU_OAUTH_CLIENT_ID)
    set(OKOU_OAUTH_CLIENT_ID "0Gi07VGzHfIoEJjk")
endif()
if(NOT DEFINED OKOU_APP_VERSION)
    set(OKOU_APP_VERSION "0.1.12")
endif()

set(PROJECT_VER "${OKOU_APP_VERSION}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(okou-pulse-349)
