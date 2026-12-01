
add_executable(shadowmap_sample
  main.cpp
  Renderer.cpp
  WorldRenderer.cpp
  App.cpp
)

target_link_libraries(shadowmap_sample
  PRIVATE glfw etna glm::glm wsi gui scene render_utils)

target_add_shaders(shadowmap_sample
  shaders/simple.vert
  shaders/simple_shadow.frag
)
