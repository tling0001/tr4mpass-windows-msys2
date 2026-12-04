# This Makefile builds only the read-only Windows diagnostics utility.
# It intentionally does not include or link the main application's modules.

CC = gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2
LDLIBS = -lsetupapi

TARGET = device_inventory.exe
SOURCE = device_inventory.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SOURCE)
	$(CC) $(CFLAGS) $(SOURCE) -o $(TARGET) $(LDLIBS)

clean:
	rm -f $(TARGET)
