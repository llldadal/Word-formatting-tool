add_library(EditorUiRender STATIC
    UiRenderModule.cpp
    CanvasWidget.cpp
    CanvasWidget.h
    MainWindow.cpp
    MainWindow.h
    MainWindow.ui
    ContainerOverlay.h
    ContainerOverlay.cpp
    ContextMenuBuilder.h
    ContextMenuBuilder.cpp
    Theme.h
    PageCanvasGeometry.h
    resources/ui.qrc
)

set_target_properties(EditorUiRender PROPERTIES AUTOUIC ON AUTOMOC ON AUTORCC ON)

target_link_libraries(EditorUiRender
    PUBLIC
        EditorData
        EditorLayout
        EditorInteraction
        Qt6::Widgets
)

target_include_directories(EditorUiRender PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
