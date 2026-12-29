CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra
GTK_CFLAGS := $(shell pkg-config --cflags gtk4 cairo) -I third_party/libadwaita -I core
GTK_LIBS := $(shell pkg-config --libs gtk4 cairo) -l:libadwaita-1.so.0
CORE_CFLAGS := $(shell pkg-config --cflags --libs glib-2.0) -I core
QT_CFLAGS := $(shell pkg-config --cflags Qt6Widgets Qt6Gui Qt6Core) -I core
QT_LIBS := $(shell pkg-config --libs Qt6Widgets Qt6Gui Qt6Core)
X11_CFLAGS := $(shell pkg-config --cflags x11 xft xrender libjpeg)
X11_LIBS := $(shell pkg-config --libs x11 xft xrender libjpeg)

all: libpocketcam-core.so pocketcam-gtk pocketcam-kde pocketcam-native

libpocketcam-core.so: core/pocketcam_core.cpp core/pocketcam_core.hpp
	$(CXX) $(CXXFLAGS) -fPIC -shared $(CORE_CFLAGS) -o $@ core/pocketcam_core.cpp -ljpeg -lpthread

pocketcam-gtk: pocketcam_gtk.cpp libpocketcam-core.so core/pocketcam_core.hpp
	$(CXX) $(CXXFLAGS) $(GTK_CFLAGS) -o $@ pocketcam_gtk.cpp $(GTK_LIBS) -L. -Wl,-rpath,'$$ORIGIN' -lpocketcam-core -lpthread

pocketcam-kde: pocketcam_kde.cpp libpocketcam-core.so core/pocketcam_core.hpp
	$(CXX) $(CXXFLAGS) $(QT_CFLAGS) -o $@ pocketcam_kde.cpp $(QT_LIBS) -L. -Wl,-rpath,'$$ORIGIN' -lpocketcam-core -lpthread

pocketcam-native: pocketcam_native.cpp
	$(CXX) $(CXXFLAGS) $(X11_CFLAGS) -o $@ $< $(X11_LIBS) -lpthread

clean:
	rm -f libpocketcam-core.so pocketcam-gtk pocketcam-kde pocketcam-native

.PHONY: all clean
