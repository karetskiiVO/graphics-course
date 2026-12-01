add_executable(deferred
  main.cpp
  App.cpp
  Decals.cpp
  RockModel.cpp
  ../instancing/RockScatter.cpp
)

target_link_libraries(deferred
  PRIVATE glfw etna glm::glm wsi gui tinygltf)

get_target_property(terrain_build_dir terrain BINARY_DIR)
target_compile_definitions(deferred PRIVATE TERRAIN_SHADERS_ROOT="${terrain_build_dir}/shaders/")

set(rock_vertex_source "${CMAKE_CURRENT_SOURCE_DIR}/../instancing/shaders/rocks.vert")
set(rock_vertex_output "${CMAKE_CURRENT_BINARY_DIR}/shaders/rocks-invariant.vert.spv")
add_custom_command(
  OUTPUT "${rock_vertex_output}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
  COMMAND ${glslang_validator} -V --preamble-text "invariant gl_Position;"
          "${rock_vertex_source}" -o "${rock_vertex_output}" --depfile "${rock_vertex_output}.d"
  DEPENDS "${rock_vertex_source}" "${CMAKE_CURRENT_LIST_FILE}"
  DEPFILE "${rock_vertex_output}.d"
  VERBATIM
)
add_custom_target(deferred_rock_vertex DEPENDS "${rock_vertex_output}")
add_dependencies(deferred terrain_shaders deferred_rock_vertex)

target_add_shaders(deferred
  shaders/terrain.frag
  shaders/rocks.frag
  shaders/fullscreen.vert
  shaders/decals.vert
  shaders/decals.frag
  shaders/lighting.frag
)
