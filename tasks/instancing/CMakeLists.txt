add_executable(instancing
  main.cpp
  App.cpp
  RockModel.cpp
  RockScatter.cpp
)

target_link_libraries(instancing
  PRIVATE glfw etna glm::glm wsi gui)

target_include_directories(instancing SYSTEM PRIVATE "${tinygltf_SOURCE_DIR}")

add_dependencies(instancing terrain_shaders)
get_target_property(terrain_build_dir terrain BINARY_DIR)
target_compile_definitions(instancing PRIVATE TERRAIN_SHADERS_ROOT="${terrain_build_dir}/shaders/")

target_add_shaders(instancing
  shaders/rocks.vert
  shaders/rocks.frag
)
