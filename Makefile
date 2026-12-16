CC      ?= cc
CFLAGS  ?= -std=c99 -Wall -Wextra -Werror -O2
CPPFLAGS = -Iinclude
CORE = src/ma_json.c src/ma_route.c src/ma_fast.c src/ma_sse.c src/ma_buf.c src/ma_ctx.c \
       src/ma_tools.c src/ma_req.c src/ma_agent.c src/ma_util.c
SAN = -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1
TESTS = test_json test_sse test_ctx test_agent

.PHONY: all test bench example clean

all: build/libminiagent.a

build/libminiagent.a: $(CORE) $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $(CORE)
	mv *.o build/
	ar rcs $@ build/*.o

build/test_%: tests/test_%.c $(CORE) $(wildcard include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) $(CPPFLAGS) tests/test_$*.c $(CORE) -o $@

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

clean:
	rm -rf build
