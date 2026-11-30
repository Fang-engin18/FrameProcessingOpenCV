cmake_minimum_required(VERSION 3.20)
project(weed_infer LANGUAGES CXX)
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)
find_path(ORT_INCLUDE onnxruntime_cxx_api.h HINTS "${ORT_ROOT}/include" PATH_SUFFIXES onnxruntime onnxruntime/core/session REQUIRED)
find_library(ORT_LIB onnxruntime HINTS "${ORT_ROOT}/lib" REQUIRED)
add_executable(weed_infer main.cpp)
target_compile_features(weed_infer PRIVATE cxx_std_17)
target_include_directories(weed_infer PRIVATE ${ORT_INCLUDE} ${OpenCV_INCLUDE_DIRS})
target_link_libraries(weed_infer PRIVATE ${ORT_LIB} ${OpenCV_LIBS})
if(WIN32 AND EXISTS "${ORT_ROOT}/lib/onnxruntime.dll")
  add_custom_command(TARGET weed_infer POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${ORT_ROOT}/lib/onnxruntime.dll" "$<TARGET_FILE_DIR:weed_infer>")
endif()

