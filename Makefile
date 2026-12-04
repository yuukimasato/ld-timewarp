CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -fPIC -pthread
LDLIBS  ?= -ldl
PREFIX  ?= /usr/local
LIBDIR  ?= $(PREFIX)/lib
BINDIR  ?= $(PREFIX)/bin

TARGET  = libtimewarp.so
SRC     = src/timewarp.c
EXAMPLE = examples/timesleep

all: $(TARGET) $(EXAMPLE)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -shared -o $@ $< $(LDLIBS)

$(EXAMPLE): examples/timesleep.c
	$(CC) $(CFLAGS) -o $@ $<

test: all
	./tests/run_tests.sh

install: all
	install -d $(DESTDIR)$(LIBDIR) $(DESTDIR)$(BINDIR)
	install -m 0755 $(TARGET) $(DESTDIR)$(LIBDIR)/$(TARGET)
	install -m 0755 scripts/timewarp $(DESTDIR)$(BINDIR)/timewarp

clean:
	rm -f $(TARGET) $(EXAMPLE)

.PHONY: all test install clean
