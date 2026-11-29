add_executable(shadowmap
  main.cpp
  App.cpp
  ShadowMap.cpp
  ShadowRocks.cpp
  ../skybox/Skybox.cpp
  ../deferred/Decals.cpp
  ../deferred/RockModel.cpp
  ../instancing/RockScatter.cpp
)

target_include_directories(shadowmap PRIVATE ../deferred ../skybox)
target_link_libraries(shadowmap PRIVATE glfw etna glm::glm wsi gui tinygltf)

add_dependencies(shadowmap terrain_shaders deferred_shaders deferred_rock_vertex skybox_shaders)
get_target_property(terrain_build_dir terrain BINARY_DIR)
get_target_property(deferred_build_dir deferred BINARY_DIR)
get_target_property(skybox_build_dir skybox BINARY_DIR)
target_compile_definitions(shadowmap PRIVATE
  TERRAIN_SHADERS_ROOT="${terrain_build_dir}/shaders/"
  DEFERRED_SHADERS_ROOT="${deferred_build_dir}/shaders/"
  SKYBOX_SHADERS_ROOT="${skybox_build_dir}/shaders/"
)

target_add_shaders(shadowmap
  shaders/lighting.frag
  shaders/shadow_rocks.vert
  shaders/moments.comp
)
