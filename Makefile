# Makefile for pdfblur

CC      = cc
VERSION = 0.2.0
CFLAGS  = -O2 -Wall -Wextra -std=c99 -DVERSION=\"$(VERSION)\"
LDFLAGS = -lm

TARGET  = pdfblur
SRC     = pdfblur.c

PREFIX  = /usr/local
BINDIR  = $(PREFIX)/bin

.PHONY: all clean install uninstall

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f $(TARGET)

install: $(TARGET)
	mkdir -p $(BINDIR)
	cp $(TARGET) $(BINDIR)/

uninstall:
	rm -f $(BINDIR)/$(TARGET)
