CC = gcc
CFLAGS = -Wall -Wextra -g
TARGET = tinyshell

SRC = tinyshell.c

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET)

clean:
	rm -f $(TARGET)
