CC      = gcc
CFLAGS  = -D_GNU_SOURCE -Wall -Wextra -O2 -Iinclude $(shell pkg-config --cflags ncursesw 2>/dev/null || echo "-I/usr/include/ncursesw")
LDFLAGS = $(shell pkg-config --libs ncursesw 2>/dev/null || echo "-lncursesw") -ltinfo -lcurl -lm

SRC = src/main.c src/ui.c src/ai.c src/parser.c src/render.c src/safety.c src/cJSON.c src/config.c
OBJ = $(SRC:.c=.o)
BIN = snowfox-ai

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) $(BIN)

.PHONY: all clean
