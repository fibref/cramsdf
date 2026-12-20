add_executable(cramsdf_testbed
  main.cpp
  config.h
  config.cpp
  atlas.h
  atlas.cpp
  renderer.h
  renderer.cpp
)

set_property(TARGET cramsdf_testbed PROPERTY CXX_STANDARD 20)

target_link_libraries(cramsdf_testbed PRIVATE
  cramsdf
  d3d11
  dxgi
  d3dcompiler
  dwrite
  windowscodecs
  ole32
  user32
)

add_custom_command(TARGET cramsdf_testbed POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:cramsdf>
    $<TARGET_FILE_DIR:cramsdf_testbed>
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/testbed.conf"
    "$<TARGET_FILE_DIR:cramsdf_testbed>/testbed.conf"
)
