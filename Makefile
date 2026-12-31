CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -std=c11

TARGET = olsrsd
SRCS = main.c routing.c netlink.c

all: $(TARGET)

$(TARGET): $(SRCS) olsrs.h
	$(CC) $(CFLAGS) -o $(TARGET) $(SRCS)

clean:
	rm -f $(TARGET)
