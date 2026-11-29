CC = gcc
CFLAGS = -Wall -Wextra -O2

all:
	$(CC) $(CFLAGS) src/bundler.c -o pyinstaller09

clean:
	rm -f pyinstaller09
