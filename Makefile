CC      ?= cc
CFLAGS  ?= -std=c99 -Wall -Wextra -Werror -O2
CPPFLAGS = -Iinclude -Ithird_party/termbox2 -DMA_ENABLE_PROVIDERS
PURE_CORE = src/ma_json.c src/ma_route.c src/ma_fast.c src/ma_sse.c src/ma_buf.c src/ma_ctx.c \
            src/ma_tools.c src/ma_req.c src/ma_agent.c src/ma_util.c
COMPAT = src/compat/ma_config.c src/compat/ma_jw.c \
         src/compat/ma_prov.c src/compat/ma_req_prov.c \
         src/compat/ma_tool_args.c
CORE = $(PURE_CORE) $(COMPAT)
LINUX = src/platform/linux/ma_config_host.c src/platform/linux/ma_http_linux.c
LINUX_TOOLS = src/platform/linux/ma_tools_linux.c
TUI = src/tui/ma_tui.c src/platform/linux/ma_tui_terminal.c
SAN = -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1
TESTS = test_json test_sse test_ctx test_agent test_config test_prov test_tools
CURL_CFLAGS ?= $(shell pkg-config --cflags libcurl 2>/dev/null)
CURL_LIBS   ?= $(shell pkg-config --libs libcurl 2>/dev/null || printf '%s' '-lcurl')

.PHONY: all test bench example api-client tui test-http clean

all: build/libminiagent.a

build/libminiagent.a: $(CORE) $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $(CORE)
	mv *.o build/
	ar rcs $@ build/*.o

build/test_%: tests/test_%.c $(CORE) $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) $(CPPFLAGS) tests/test_$*.c $(CORE) -o $@

build/test_tools: tests/test_tools.c $(CORE) $(LINUX_TOOLS) $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) $(CPPFLAGS) tests/test_tools.c $(CORE) $(LINUX_TOOLS) -o $@

test: $(addprefix build/,$(TESTS))
	@for t in $(TESTS); do echo "== $$t =="; ./build/$$t || exit 1; done
	@echo "ALL TESTS PASSED (ASan + UBSan)"

build/bench: bench/bench.c $(CORE) third_party/jsmn.h third_party/cJSON.c third_party/cJSON.h
	@mkdir -p build
	$(CC) -std=c99 -O3 -Wall -Iinclude -Ithird_party bench/bench.c $(CORE) third_party/cJSON.c -o $@

bench: build/bench
	./build/bench

build/platform_loop: examples/platform_loop.c $(CORE) $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) examples/platform_loop.c $(CORE) -o $@

example: build/platform_loop
	./build/platform_loop

build/api_client: examples/api_client.c $(CORE) $(LINUX) \
                  $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) $(CURL_CFLAGS) examples/api_client.c $(CORE) \
		$(LINUX) $(CURL_LIBS) -o $@

api-client: build/api_client

test-http: build/api_client build/mini-agent-tui
	python3 tests/test_http_mock.py

build/mini-agent-tui: examples/tui_linux.c $(CORE) $(LINUX) $(LINUX_TOOLS) $(TUI) \
                      $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) $(CURL_CFLAGS) examples/tui_linux.c $(CORE) \
		$(LINUX) $(LINUX_TOOLS) $(TUI) $(CURL_LIBS) -o $@

tui: build/mini-agent-tui

clean:
	rm -rf build
