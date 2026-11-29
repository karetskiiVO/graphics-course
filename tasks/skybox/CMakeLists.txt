add_executable(skybox
  main.cpp
  App.cpp
  Skybox.cpp
  ../deferred/Decals.cpp
  ../deferred/RockModel.cpp
  ../instancing/RockScatter.cpp
)

target_include_directories(skybox PRIVATE ../deferred)
target_link_libraries(skybox PRIVATE glfw etna glm::glm wsi gui tinygltf)

add_dependencies(skybox terrain_shaders deferred_shaders deferred_rock_vertex)
get_target_property(terrain_build_dir terrain BINARY_DIR)
get_target_property(deferred_build_dir deferred BINARY_DIR)
target_compile_definitions(skybox PRIVATE
  TERRAIN_SHADERS_ROOT="${terrain_build_dir}/shaders/"
  DEFERRED_SHADERS_ROOT="${deferred_build_dir}/shaders/"
)

target_add_shaders(skybox
  shaders/lighting.frag
  shaders/sky_bake.comp
  shaders/sky_noise.comp
)
