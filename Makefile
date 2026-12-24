# MMX-Zero — CardputerZero native fbdev app
APP := mmxzero
SRC_DIR := src
BUILD := build

CXX_SRCS := main.cpp gfx.cpp config.cpp net.cpp providers.cpp imu.cpp eco.cpp camera.cpp portal.cpp keys.cpp ui.cpp
JSON_C := src/third_party/cJSON.c
FONT_CPP := src/font/ui_fonts_data.cpp
CFLAGS_COMMON := -O2 -std=c++17 -Wall -Wno-unused-variable -Wno-unused-but-set-variable -Wno-format-truncation -I$(SRC_DIR) -I$(SRC_DIR)/third_party -I$(SRC_DIR)/font

# ---- host (x86_64) build for screenshot / logic testing
host: $(BUILD)/$(APP)-host
$(BUILD)/$(APP)-host: $(addprefix $(SRC_DIR)/,$(CXX_SRCS)) $(FONT_CPP) $(JSON_C) $(wildcard $(SRC_DIR)/*.h $(SRC_DIR)/font/*.h $(SRC_DIR)/third_party/*.h)
	mkdir -p $(BUILD)
	g++ $(CFLAGS_COMMON) $(addprefix $(SRC_DIR)/,$(CXX_SRCS)) $(FONT_CPP) -x c $(JSON_C) -o $@ -lpthread -ldl -lm

# ---- cross build for CardputerZero (aarch64 Linux, glibc 2.36) using ziglang cc
ZIG := python3 -m ziglang
arm: $(BUILD)/$(APP)-arm64
$(BUILD)/cJSON.arm.o: $(JSON_C) $(SRC_DIR)/third_party/cJSON.h
	mkdir -p $(BUILD)
	$(ZIG) cc -target aarch64-linux-gnu.2.28 -O2 -I$(SRC_DIR)/third_party -c $(JSON_C) -o $@
$(BUILD)/$(APP)-arm64: $(addprefix $(SRC_DIR)/,$(CXX_SRCS)) $(FONT_CPP) $(BUILD)/cJSON.arm.o $(wildcard $(SRC_DIR)/*.h $(SRC_DIR)/font/*.h $(SRC_DIR)/third_party/*.h)
	mkdir -p $(BUILD)
	$(ZIG) c++ -target aarch64-linux-gnu.2.28 -O2 -std=c++17 -w -I$(SRC_DIR) -I$(SRC_DIR)/third_party -I$(SRC_DIR)/font $(addprefix $(SRC_DIR)/,$(CXX_SRCS)) $(FONT_CPP) $(BUILD)/cJSON.arm.o -o $@ -lpthread -ldl -lm

clean:
	rm -rf $(BUILD) out
.PHONY: host arm clean