CC = gcc
CFLAGS = -Wall -Wextra -O2 -Iinclude $(shell pkg-config --cflags ncursesw 2>/dev/null || echo "-I/usr/include/ncursesw")
LDFLAGS = $(shell pkg-config --libs ncursesw 2>/dev/null || echo "-lncursesw") -lcurl -lm

SRC = src/main.c src/ui.c src/gemini.c src/parser.c src/safety.c
OBJ = $(SRC:.c=.o)

snowfox-ai: $(OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) snowfox-ai
