QT += widgets
TEMPLATE = app
TARGET = TheWorldInWindows
VERSION = 1.4.0.0
QMAKE_TARGET_PRODUCT = "The World in Windows"
QMAKE_TARGET_DESCRIPTION = "The World in Windows Sketchbook Puzzle"
QMAKE_TARGET_INTERNALNAME = $$TARGET
isEmpty(QMAKE_TARGET_COMPANY): QMAKE_TARGET_COMPANY = $$QMAKE_TARGET_PRODUCT
CONFIG += c++17 release
CONFIG -= console debug debug_and_release
# qmake uses this flag for the resource's file type. The executable's Qt DLLs remain dynamic.
win32:CONFIG -= shared
DESTDIR = release
OBJECTS_DIR = build/obj
MOC_DIR = build/moc
RCC_DIR = build/rcc
INCLUDEPATH += src
win32:LIBS += -lwinmm -luser32
win32:RC_ICONS = resources/app_icon.ico

SOURCES += src/main.cpp \
    src/core/LevelLoader.cpp \
    src/audio/SoundEngine.cpp \
    src/physics/WorldSimulation.cpp \
    src/render/RenderCache.cpp \
    src/render/PencilAssets.cpp \
    src/render/Handwriting.cpp \
    src/render/SketchVfx.cpp \
    src/render/SketchPainter.cpp \
    src/ui/BackdropWindow.cpp \
    src/ui/PaperWindow.cpp \
    src/ui/TitleWindow.cpp \
    src/ui/GameController.cpp

HEADERS += src/core/Types.h \
    src/core/LevelData.h \
    src/core/LevelLoader.h \
    src/audio/SoundEngine.h \
    src/physics/WorldSimulation.h \
    src/render/RenderCache.h \
    src/render/PencilAssets.h \
    src/render/Handwriting.h \
    src/render/SketchVfx.h \
    src/render/SketchPainter.h \
    src/ui/BackdropWindow.h \
    src/ui/PaperWindow.h \
    src/ui/TitleWindow.h \
    src/ui/GameController.h

DISTFILES += levels/windows_levels.json
windows_levels.files = levels/windows_levels.json
windows_levels.prefix = /
RESOURCES += windows_levels

win32 {
    release_path = $$shell_quote($$shell_path($$OUT_PWD/release))
    levels_path = $$shell_quote($$shell_path($$OUT_PWD/release/levels))
    audio_path = $$shell_quote($$shell_path($$OUT_PWD/release/audio))
    platforms_path = $$shell_quote($$shell_path($$OUT_PWD/release/platforms))
    qt_bin = $$[QT_INSTALL_BINS]
    qt_plugins = $$[QT_INSTALL_PLUGINS]
    QMAKE_POST_LINK += if not exist $$levels_path $$QMAKE_MKDIR $$levels_path $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += if not exist $$audio_path $$QMAKE_MKDIR $$audio_path $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += if not exist $$platforms_path $$QMAKE_MKDIR $$platforms_path $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += $$QMAKE_COPY $$shell_quote($$shell_path($$PWD/levels/windows_levels.json)) $$levels_path $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += $$QMAKE_COPY $$shell_quote($$shell_path($$PWD/audio/README.txt)) $$audio_path $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += if exist $$shell_quote($$shell_path($$PWD/audio/bgm.mp3)) $$QMAKE_COPY $$shell_quote($$shell_path($$PWD/audio/bgm.mp3)) $$audio_path $$escape_expand(\\n\\t)
    runtime_files = Qt6Core.dll Qt6Gui.dll Qt6Widgets.dll
    for(runtime, runtime_files) {
        QMAKE_POST_LINK += $$QMAKE_COPY $$shell_quote($$shell_path($$qt_bin/$$runtime)) $$release_path $$escape_expand(\\n\\t)
    }
    mingw_bin = $$clean_path($$qt_bin/../../../Tools/mingw1120_64/bin)
    mingw_files = libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll
    for(runtime, mingw_files) {
        QMAKE_POST_LINK += $$QMAKE_COPY \"$$shell_path($$mingw_bin/$$runtime)\" \"$$shell_path($$OUT_PWD/release/$$runtime)\" $$escape_expand(\\n\\t)
    }
    QMAKE_POST_LINK += $$QMAKE_COPY $$shell_quote($$shell_path($$qt_plugins/platforms/qwindows.dll)) $$platforms_path $$escape_expand(\\n\\t)
    qt_conf = $$shell_quote($$shell_path($$OUT_PWD/release/qt.conf))
    QMAKE_POST_LINK += > $$qt_conf echo [Paths] $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += >> $$qt_conf echo Prefix = . $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += >> $$qt_conf echo Plugins = .
}
