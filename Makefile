# OBS Live Suite: build with g++ and pkg-config (no CMake needed).
NAME       := obs-live-suite
PLUGIN_DIR := $(HOME)/.config/obs-studio/plugins/$(NAME)
# Electron runtime for the TikTok login window (the unpacked app build).
ELECTRON_DIR ?= $(HOME)/Projects/Apps/tiktok-live-studio-linux/dist/linux-unpacked
ELECTRON_BIN ?= live-studio-linux
# Existing overlays from the stream-deck project.
OVERLAY_SRC ?= $(HOME)/.gemini/antigravity/scratch/obs-webcam-controller/studio_assets/overlays

PKGS     := libobs obs-frontend-api Qt6Widgets Qt6Network libcurl
CXXFLAGS := -std=c++20 -O2 -g -fPIC -Wall -Wextra -Wno-unused-parameter -I/usr/include/obs -Ithird_party/simde \
            $(filter-out -std=% -Werror -fvisibility=hidden,$(shell pkg-config --cflags $(PKGS)))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

SRC := src/plugin.cpp src/tiktok.cpp src/session.cpp src/hud.cpp src/http.cpp src/twitch.cpp src/youtube.cpp src/chatdock.cpp
OBJ := $(SRC:src/%.cpp=build/%.o)

.PHONY: all install uninstall clean

all: build/$(NAME).so

build/%.o: src/%.cpp src/*.hpp
	@mkdir -p build
	g++ $(CXXFLAGS) -c $< -o $@

build/$(NAME).so: $(OBJ)
	g++ -shared -o $@ $(OBJ) $(LDLIBS)

install: build/$(NAME).so
	mkdir -p $(PLUGIN_DIR)/bin/64bit $(PLUGIN_DIR)/data/overlays $(PLUGIN_DIR)/data/locale
	install -m 755 build/$(NAME).so $(PLUGIN_DIR)/bin/64bit/$(NAME).so
	cp data/locale/en-US.ini $(PLUGIN_DIR)/data/locale/
	cp data/overlays/*.html $(PLUGIN_DIR)/data/overlays/
	for f in stream_chat.html stream_hud.html streamer_dock.html; do \
	  [ -f $(PLUGIN_DIR)/data/overlays/$$f ] || cp $(OVERLAY_SRC)/$$f $(PLUGIN_DIR)/data/overlays/; done
	@if [ ! -x $(PLUGIN_DIR)/data/login-helper/obs-tiktok-login ]; then \
	  echo "Installing the login helper runtime from $(ELECTRON_DIR)"; \
	  mkdir -p $(PLUGIN_DIR)/data/login-helper; \
	  cp -a $(ELECTRON_DIR)/. $(PLUGIN_DIR)/data/login-helper/; \
	  rm -f $(PLUGIN_DIR)/data/login-helper/resources/app.asar $(PLUGIN_DIR)/data/login-helper/resources/app-update.yml; \
	  mv $(PLUGIN_DIR)/data/login-helper/$(ELECTRON_BIN) $(PLUGIN_DIR)/data/login-helper/obs-tiktok-login; \
	fi
	mkdir -p $(PLUGIN_DIR)/data/login-helper/resources/app
	cp login-helper/main.js login-helper/package.json $(PLUGIN_DIR)/data/login-helper/resources/app/
	@echo "Installed to $(PLUGIN_DIR); restart OBS."

uninstall:
	rm -rf $(PLUGIN_DIR)

clean:
	rm -rf build
