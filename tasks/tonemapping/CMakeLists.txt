add_executable(tonemapping
  main.cpp
  App.cpp
  ToneMapping.cpp
  ../shadowmap/ShadowMap.cpp
  ../shadowmap/ShadowRocks.cpp
  ../skybox/Skybox.cpp
  ../deferred/Decals.cpp
  ../deferred/RockModel.cpp
  ../instancing/RockScatter.cpp
)

target_include_directories(tonemapping PRIVATE ../shadowmap ../deferred ../skybox)
target_link_libraries(tonemapping PRIVATE glfw etna glm::glm wsi gui tinygltf)

add_dependencies(tonemapping terrain_shaders deferred_shaders deferred_rock_vertex skybox_shaders shadowmap_shaders)
foreach(task terrain deferred skybox shadowmap)
  string(TOUPPER "${task}" upper_task)
  get_target_property(shader_build_dir ${task} BINARY_DIR)
  target_compile_definitions(tonemapping PRIVATE ${upper_task}_SHADERS_ROOT="${shader_build_dir}/shaders/")
endforeach()

target_add_shaders(tonemapping
  shaders/lighting.frag
  shaders/luminance_range.comp
  shaders/histogram.comp
  shaders/tonemap_curve.comp
  shaders/postprocess.frag
)
