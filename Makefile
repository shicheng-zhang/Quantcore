# QuantCore C build. One language, one build.
#
#   make        build build/libquantcore.a and build/quantcore
#   make test   build and run every tests/test_*.c program
#   make clean

CC ?= cc
AR ?= ar
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS += -Iinclude -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
LDLIBS := -lm -lpthread -lssl -lcrypto -lsqlite3
BUILD := build

LIB_SRCS := \
	src/feature_engine.c \
	src/risk_engine.c \
	src/validation.c \
	src/black_scholes.c \
	src/backtester.c \
	src/portfolio.c \
	src/stat_arb.c \
	src/alpha_hunter.c \
	src/prediction.c \
	src/paper_ledger.c \
	src/tick_store.c \
	src/provider.c \
	src/seed_guard.c \
	src/slippage.c \
	src/broker.c \
	src/exec_algos.c \
	src/cio.c \
	src/order_book.c \
	src/audit_ledger.c \
	src/spsc_queue.c \
	src/microstructure.c \
	src/ghost_exchange.c \
	src/institutional_ops.c \
	src/rl_policy.c \
	src/hivemind.c \
	src/engine_main.c \
	src/json.c \
	src/security.c \
	src/http_server.c \
	src/day_trading.c \
	src/macro.c \
	src/alt_data.c \
	src/market_data.c \
	src/time_machine.c \
	src/hivemind_daemon.c \
	src/supervisor.c \
	src/api.c \
	src/api_extra.c \
	src/pages.c
LIB_OBJS := $(LIB_SRCS:src/%.c=$(BUILD)/%.o)
LIB := $(BUILD)/libquantcore.a
BIN := $(BUILD)/quantcore
RUN_BIN := $(BUILD)/quantcore-run

TEST_SRCS := $(wildcard tests/test_*.c)
TEST_BINS := $(patsubst tests/%.c,$(BUILD)/%,$(TEST_SRCS))

.PHONY: all test clean run

all: $(LIB) $(BIN) $(RUN_BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	$(AR) rcs $@ $^

$(BIN): src/main.c $(LIB) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LIB) $(LDFLAGS) $(LDLIBS) -o $@

$(RUN_BIN): src/launcher.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LDFLAGS) -o $@
$(BUILD)/%: tests/%.c $(LIB) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LIB) $(LDFLAGS) $(LDLIBS) -o $@

test: $(TEST_BINS)
	@set -e; for t in $(TEST_BINS); do ./$$t; done

run: all
	./$(RUN_BIN)

clean:
	rm -rf $(BUILD)
