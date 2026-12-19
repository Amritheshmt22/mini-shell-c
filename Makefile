# minish - a small Unix shell
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2 -g
LDFLAGS ?=

SRC = src/shell.c src/parse.c
OBJ = $(SRC:.c=.o)
BIN = minish

.PHONY: all test clean

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS)

src/%.o: src/%.c src/parse.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(BIN)
	./tests/test_shell.sh

clean:
	rm -f $(BIN) $(OBJ)
