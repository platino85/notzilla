# NotZilla 98 (Win98 SafeBrowser engine) - Makefile
#
#   make            cross-compile build/notzilla98.exe (MinGW-w64, i686)
#   make win11      build/notzilla98-win11.exe (standard CRT start-up, ASLR/DEP)
#   make test       build and run the portable unit tests on the host
#   make imports    list the DLL functions the .exe imports
#   make check98    audit: subsystem, DLLs, post-Win98 APIs, P6/SSE opcodes, icon
#   make release    build/NOTZILLA98-<ver>/ + .zip (both exes, INI, TXT files)
#   make clean
#
# Needs i686-w64-mingw32-gcc and -g++ (win32 threads), windres, python3, zip.
# Targets Windows 98 SE: PE subsystem 4.10, ANSI Win32 only, Pentium (i586)
# instruction set (no CMOV/MMX/SSE), static libgcc, only system DLLs present on a
# stock Win98 SE install (kernel32, user32, gdi32, msvcrt; ws2_32 loaded at
# run time).

CROSS   ?= i686-w64-mingw32-
CC      := $(CROSS)gcc
CXX     := $(CROSS)g++
WINDRES := $(CROSS)windres
OBJDUMP := $(CROSS)objdump
HOSTCC  ?= gcc
ARCH    ?= i586          # set istruzioni P5 (niente CMOV/SSE/MMX), ottimizzato per P6: Pentium II/III

BUILD   := build
TARGET  := $(BUILD)/notzilla98.exe

SRC     := src/main.c src/ui_win98.c src/ui_forms.c src/stream_parser.c src/qr_render.c \
           src/url.c src/net_tls.c src/extractors.c src/compat.c \
           src/startup.c src/image.c src/ui_chrome.c src/prefs.c src/print.c \
           src/net_async.c src/json.c src/trust_anchors.c src/ui_tabs.c \
           src/video_core.c src/vc_openh264.c src/cxx_rt.c src/video_win.c src/yt_discover.c src/lang.c src/lang_pages.c src/download.c src/yt_login.c src/ddoverlay.c \
           src/nzjs.c src/js_page.c src/qjs_win98.c
BEARSSL := $(shell find vendor/bearssl/src -name '*.c' | sort)
H264BSD := $(sort $(wildcard vendor/h264bsd/*.c))
# AAC audio: PacketVideo decoder from Android (Apache 2.0, see vendor/pvaac/NOTZILLA.txt)
PVAAC   := $(sort $(wildcard vendor/pvaac/*.c))
# H.264 Main/High: OpenH264 decoder (BSD, C++ without exceptions/RTTI, no assembly; see vendor/openh264/NOTZILLA.txt)
OH264   := $(sort $(wildcard vendor/openh264/common/src/*.cpp vendor/openh264/decoder/core/src/*.cpp vendor/openh264/decoder/plus/src/*.cpp))
OHINC   := -Ivendor/openh264/api/wels -Ivendor/openh264/common/inc -Ivendor/openh264/decoder/core/inc -Ivendor/openh264/decoder/plus/inc
# JavaScript (optional, off by default): QuickJS 2026-06-04 (Bellard, MIT, see vendor/quickjs/NOTZILLA.txt)
QUICKJS := vendor/quickjs/quickjs.c vendor/quickjs/libregexp.c vendor/quickjs/libunicode.c vendor/quickjs/cutils.c vendor/quickjs/dtoa.c
VENDOR  := vendor/qrcodegen/qrcodegen.c $(BEARSSL) $(H264BSD) $(PVAAC) $(QUICKJS)
# BearSSL: portable C only (no SSE2/AES-NI/x86 RDRAND; Win98 lacks the
# CryptoAPI-free entropy and time sources, so NotZilla supplies both)
BRFLAGS := -Ivendor/bearssl/inc -Ivendor/bearssl/src \
           -DBR_USE_WIN32_RAND=0 -DBR_USE_WIN32_TIME=0 -DBR_USE_URANDOM=0 -DBR_USE_UNIX_TIME=0 \
           -DBR_RDRAND=0 -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_POWER8=0 -DBR_INT128=0 -DBR_UMUL128=0
OHC     := vendor/openh264/common/src/crt_util_safe_x_nz.c
OBJ     := $(patsubst %.c,$(BUILD)/%.o,$(SRC) $(VENDOR) $(OHC)) $(patsubst %.cpp,$(BUILD)/%.o,$(OH264)) $(BUILD)/res/notzilla_res.o

CFLAGS  := -std=c99 -O2 -march=$(ARCH) -mtune=pentium2 -mno-sse -mno-sse2 -mno-mmx -mno-3dnow \
           -Wall -Wextra -Wno-unused-parameter \
           -DWINVER=0x0400 -D_WIN32_WINNT=0x0400 -D_WIN32_WINDOWS=0x0410 -D_WIN32_IE=0x0400 \
           -D__USE_MINGW_ANSI_STDIO=0 -fno-stack-protector -fno-asynchronous-unwind-tables \
           -ffunction-sections -fdata-sections $(BRFLAGS)
LDFLAGS := -mwindows -static -static-libgcc -s -nostartfiles -Wl,-e,_sb_start \
           -Wl,--subsystem,windows:4.10 \
           -Wl,--major-os-version,4 -Wl,--minor-os-version,10 \
           -Wl,--disable-dynamicbase,--disable-nxcompat -Wl,--gc-sections
LIBS    := -lcomdlg32 -lcomctl32 -lwinmm -lgdi32 -luser32 -lkernel32

all: $(TARGET)

both: $(TARGET) $(TARGET11)

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LIBS)
	@echo "built $@"

$(BUILD)/%.o: %.c $(wildcard src/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

# QuickJS (upstream code): quiet, GNU C11. NZ_NO_ATOMICS drops Atomics/SharedArrayBuffer,
# which on Windows need InitOnceExecuteOnce/ConditionVariable (Vista and later).
QJSDEF  := -D_GNU_SOURCE -DNDEBUG -DNZ_NO_ATOMICS -DCONFIG_VERSION=\"2026-06-04\"
$(BUILD)/vendor/quickjs/%.o: vendor/quickjs/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu11 $(QJSDEF) -w -c -o $@ $<
# domlite.js (the minimal DOM, in JavaScript) is compiled into the exe as a C string
$(BUILD)/gen/domlite_js.h: src/domlite.js tools/embed.py
	@mkdir -p $(dir $@)
	python3 tools/embed.py $< $@ domlite_js
$(BUILD)/src/nzjs.o: src/nzjs.c src/nzjs.h $(BUILD)/gen/domlite_js.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Ivendor/quickjs -I$(BUILD)/gen -c -o $@ $<

# vendored BearSSL: quiet, it is upstream code
$(BUILD)/vendor/bearssl/%.o: vendor/bearssl/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -w -c -o $@ $<

# video decoders (upstream code): quiet, GNU C for their inline helpers
$(BUILD)/vendor/h264bsd/%.o: vendor/h264bsd/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 -w -c -o $@ $<

$(BUILD)/vendor/pvaac/%.o: vendor/pvaac/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 -include vendor/pvaac/pv_c_compat.h -w -c -o $@ $<

# OpenH264 (upstream C++): same CPU flags as the C code, no exceptions, no RTTI,
# no thread-safe statics, MSVCRT stdio (no libstdc++ is linked: src/cxx_rt.c)
OHFLAGS := -std=gnu++11 -O2 -march=$(ARCH) -mtune=pentium2 -mno-sse -mno-sse2 -mno-mmx -mno-3dnow \
           -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-asynchronous-unwind-tables -fno-stack-protector \
           -ffunction-sections -fdata-sections -DNDEBUG -D__USE_MINGW_ANSI_STDIO=0 \
           -DWINVER=0x0400 -D_WIN32_WINNT=0x0400 $(OHINC)
$(BUILD)/vendor/openh264/%.o: vendor/openh264/%.cpp
	@mkdir -p $(dir $@)
	@$(CXX) $(OHFLAGS) -w -c -o $@ $<
$(BUILD)/vendor/openh264/%.o: vendor/openh264/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 $(OHINC) -w -c -o $@ $<

$(BUILD)/src/video_core.o: src/video_core.c src/video_core.h vendor/minimp4/minimp4.h
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 -Wno-sign-compare -c -o $@ $<

$(BUILD)/res/notzilla_res.o: res/notzilla.rc res/notzilla.manifest res/notzilla.ico res/toolbar.bmp res/small.bmp res/throbber.bmp src/ui_res.h
	@mkdir -p $(dir $@)
	$(WINDRES) -O coff -I res -o $@ res/notzilla.rc

# ---- host unit tests (portable modules only) -------------------------
HOSTFLAGS := -std=c99 -Wall -Wextra -g -O1 -fsanitize=address,undefined

test: $(BUILD)/test_parser $(BUILD)/test_qr $(BUILD)/test_url $(BUILD)/test_image $(BUILD)/test_extractors $(BUILD)/test_video
	$(BUILD)/test_video
	$(BUILD)/test_image tests/data/thumb.jpg tests/data/thumb.png tests/data/huge.png tests/data/small.gif
	$(BUILD)/test_extractors
	$(BUILD)/test_parser
	$(BUILD)/test_url
	$(BUILD)/test_qr

$(BUILD)/test_parser: tests/test_parser.c src/stream_parser.c src/stream_parser.h
	@mkdir -p $(BUILD)
	$(HOSTCC) $(HOSTFLAGS) -o $@ tests/test_parser.c src/stream_parser.c

$(BUILD)/test_url: tests/test_url.c src/url.c src/stream_parser.c
	@mkdir -p $(BUILD)
	$(HOSTCC) $(HOSTFLAGS) -o $@ tests/test_url.c src/url.c src/stream_parser.c

$(BUILD)/test_qr: tests/test_qr.c src/qr_render.c vendor/qrcodegen/qrcodegen.c
	@mkdir -p $(BUILD)
	$(HOSTCC) $(HOSTFLAGS) -o $@ tests/test_qr.c src/qr_render.c vendor/qrcodegen/qrcodegen.c

$(BUILD)/test_image: tests/test_image.c src/image.c src/image.h
	@mkdir -p $(BUILD)
	$(HOSTCC) $(HOSTFLAGS) -o $@ tests/test_image.c src/image.c

$(BUILD)/test_extractors: tests/test_extractors.c src/json.c src/extractors.c src/url.c src/stream_parser.c src/lang.c src/lang_pages.c src/*.h
	@mkdir -p $(BUILD)
	$(HOSTCC) $(HOSTFLAGS) -Wno-format-truncation -o $@ tests/test_extractors.c src/json.c src/extractors.c src/url.c src/stream_parser.c src/lang.c src/lang_pages.c

# video pipeline: our code with sanitizers, the decoders without (fixed-point code shifts signed ints on purpose)
HOSTCXX ?= g++
HOSTVID := $(patsubst vendor/%.c,$(BUILD)/hostvid/%.o,$(H264BSD) $(PVAAC)) $(patsubst vendor/%.cpp,$(BUILD)/hostvid/%.o,$(OH264)) \
           $(BUILD)/hostvid/openh264/crt_nz.o
$(BUILD)/hostvid/openh264/crt_nz.o: $(OHC)
	@mkdir -p $(dir $@)
	@$(HOSTCC) -std=gnu99 -O2 -w -D_vsnprintf=vsnprintf $(OHINC) -c -o $@ $<
$(BUILD)/hostvid/%.o: vendor/%.c
	@mkdir -p $(dir $@)
	@$(HOSTCC) -std=gnu99 -O2 -w -include vendor/pvaac/pv_c_compat.h -c -o $@ $<
$(BUILD)/hostvid/%.o: vendor/%.cpp
	@mkdir -p $(dir $@)
	@$(HOSTCXX) -O2 -w -fno-exceptions -fno-rtti $(OHINC) -c -o $@ $<

$(BUILD)/test_video: tests/test_video.c src/video_core.c src/video_core.h src/vc_openh264.c src/vc_openh264.h src/json.c $(HOSTVID)
	$(HOSTCC) -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -g -O1 -fsanitize=address,undefined \
	  -c tests/test_video.c -o $(BUILD)/tv_main.o
	$(HOSTCC) -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -g -O1 -fsanitize=address,undefined \
	  -c src/video_core.c -o $(BUILD)/tv_core.o
	$(HOSTCC) -std=gnu99 -Wall -Wextra -g -O1 -fsanitize=address,undefined -c src/vc_openh264.c -o $(BUILD)/tv_oh.o
	$(HOSTCC) -std=gnu99 -g -O1 -c src/json.c -o $(BUILD)/tv_json.o
	$(HOSTCXX) -g -fsanitize=address,undefined -o $@ $(BUILD)/tv_main.o $(BUILD)/tv_core.o $(BUILD)/tv_oh.o $(BUILD)/tv_json.o $(HOSTVID) -lpthread

# HTTPS client against a local TLS server (python3 tests/tls_server.py)
HOSTBR := $(patsubst vendor/%.c,$(BUILD)/host/%.o,$(BEARSSL))
$(BUILD)/host/%.o: vendor/%.c
	@mkdir -p $(dir $@)
	@$(HOSTCC) -O2 -w -Ivendor/bearssl/inc -Ivendor/bearssl/src -c -o $@ $<
$(BUILD)/test_net: tests/test_net.c src/net_tls.c src/url.c src/stream_parser.c src/trust_anchors.c tests/data/test_ta.c $(HOSTBR)
	$(HOSTCC) -std=c99 -Wall -g -O1 -D_DEFAULT_SOURCE -Ivendor/bearssl/inc -o $@ $^
test-net: $(BUILD)/test_net
	python3 tests/tls_server.py 8443 >/dev/null 2>&1 & pid=$$!; sleep 1; $(BUILD)/test_net 8443; rc=$$?; kill $$pid; exit $$rc

imports: $(TARGET)
	$(OBJDUMP) -p $(TARGET) | grep -E "DLL Name|^\s+[0-9a-f]+\s+[0-9]+\s+\w" | sed 's/^\s*//'

# ---- Win10/11 build ----------------------------------------------------
# Same sources, standard MinGW CRT startup (no custom entry point), ASLR +
# DEP + high-entropy-free PE 6.0 header: what antivirus heuristics expect
# from an ordinary program. NOT for Windows 98 (the CRT uses CMOV, PE 6.0).
TARGET11 := $(BUILD)/notzilla98-win11.exe
OBJ11    := $(filter-out $(BUILD)/src/startup.o,$(OBJ))
LDFLAGS11 := -mwindows -static -static-libgcc -s -Wl,--subsystem,windows:6.0 \
             -Wl,--major-os-version,6 -Wl,--minor-os-version,0 \
             -Wl,--dynamicbase,--nxcompat -Wl,--gc-sections
win11: $(TARGET11)
$(TARGET11): $(OBJ11)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS11) $(LIBS)
	@echo "built $@ (Windows 10/11 only)"

check98: $(TARGET)
	sh tools/check98.sh $(TARGET) $(OBJDUMP)

clean:
	rm -rf $(BUILD)

.PHONY: all test imports check98 clean

# ---- release package: build/NOTZILLA98-<ver>/ + .zip (text files CP1252 + CRLF) ----
VER := $(shell sed -n 's/^\#define SB_VERSION *"\(.*\)"/\1/p' src/app.h)
REL := build/NOTZILLA98-$(VER)
release: $(TARGET) $(TARGET11)
	rm -rf $(REL) && mkdir -p $(REL)
	cp $(TARGET) $(REL)/NOTZILLA98.EXE
	cp $(TARGET11) $(REL)/NZ98W11.EXE
	for f in README.TXT CHANGELOG.TXT LICENZE.TXT NOTZILLA.INI; do \
	  iconv -f UTF-8 -t CP1252 dist/$$f | sed 's/\r*$$/\r/' > $(REL)/$$f; done
	cd build && rm -f NOTZILLA98-$(VER).zip && zip -qr -X NOTZILLA98-$(VER).zip NOTZILLA98-$(VER)
	@echo "release: $(REL).zip"
