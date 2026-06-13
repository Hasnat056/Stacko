CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -g
SRC     = src/main.c src/common.c src/lexer.c src/parser.c src/symbol.c src/codegen.c
TARGET  = stackoc
PREFIX  = /usr/local

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $^

install: $(TARGET)
	install -Dm755 $(TARGET) $(PREFIX)/bin/$(TARGET)

uninstall:
	rm -f $(PREFIX)/bin/$(TARGET)

test: $(TARGET)
	bash tests/run_tests.sh

clean:
	rm -f $(TARGET)

.PHONY: all install uninstall test clean
