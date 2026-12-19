ggml_add_backend_library(ggml-x1e-npu
                         ggml-x1e-npu.cpp)
target_link_libraries(ggml-x1e-npu PRIVATE ${CMAKE_DL_LIBS})
