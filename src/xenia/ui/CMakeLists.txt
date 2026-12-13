add_library(xenia-ui STATIC)
xe_platform_sources(xenia-ui ${CMAKE_CURRENT_SOURCE_DIR})
# Exclude demo and windowed_app_main files
file(GLOB _ui_exclude   "${CMAKE_CURRENT_SOURCE_DIR}/*_demo.cc"
  "${CMAKE_CURRENT_SOURCE_DIR}/windowed_app_main_*.cc"
)
if(CMAKE_SYSTEM_NAME STREQUAL "WindowsStore" AND XENIA_BUILD_EMBEDDED_UWP)
  # The launcher owns the CoreWindow and event loop. Do not compile HWND
  # implementations or their desktop-only SDK dependencies.
  list(APPEND _ui_exclude
    "${CMAKE_CURRENT_SOURCE_DIR}/window_win.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/windowed_app_context_win.cc")
endif()
get_target_property(_ui_srcs xenia-ui SOURCES)
if(_ui_exclude AND _ui_srcs)
  list(REMOVE_ITEM _ui_srcs ${_ui_exclude})
  set_target_properties(xenia-ui PROPERTIES SOURCES "${_ui_srcs}")
endif()
target_link_libraries(xenia-ui PUBLIC xenia-base)
if(CMAKE_SYSTEM_NAME STREQUAL "WindowsStore" AND XENIA_BUILD_EMBEDDED_UWP)
  target_link_libraries(xenia-ui PRIVATE dxgi WindowsApp.lib)
elseif(WIN32)
  target_link_libraries(xenia-ui PRIVATE dwmapi dxgi winmm)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(xenia-ui PRIVATE xcb X11 X11-xcb fontconfig ${GTK3_LIBRARIES})
endif()
xe_target_defaults(xenia-ui)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
   (CMAKE_SYSTEM_NAME STREQUAL "WindowsStore" AND XENIA_BUILD_EMBEDDED_UWP))
  # Japanese glyphs for ImGui. fontconfig's CJK match is often a CFF or
  # variable font that stb_truetype cannot load (see LoadJapaneseFont).
  xe_embed_binary_assets(xenia-ui "${PROJECT_SOURCE_DIR}/assets/font" font)
endif()
