cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Single source of truth for the firmware version. PROJECT_VER lands in the app
# descriptor, so runtime code reports it through esp_app_get_description()
# instead of hardcoding the string in each protocol handler.
set(PROJECT_VER "0.4.4")

project(FoloToy-AI-Passport)
