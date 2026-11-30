CC ?= gcc
CXX ?= g++
OPT ?= -O3 -march=native
FSE_DIR = third_party/fse
FSE_SRCS = $(FSE_DIR)/entropy_common.c $(FSE_DIR)/fse_compress.c $(FSE_DIR)/fse_decompress.c $(FSE_DIR)/fseU16.c $(FSE_DIR)/hist.c $(FSE_DIR)/debug.c
FSE_OBJS = $(FSE_SRCS:.c=.o)
DEFS = -DFSEU16_MAX_SYMBOL_VALUE=1023

all: pyr53 test_roundtrip

$(FSE_DIR)/%.o: $(FSE_DIR)/%.c
	$(CC) $(OPT) $(DEFS) -I$(FSE_DIR) -c $< -o $@

pyr53.o: src/pyr53.cpp src/xf16.h src/hugebuf.h include/pyr53.h
	$(CXX) $(OPT) -std=c++17 $(DEFS) -Iinclude -Isrc -I$(FSE_DIR) -c src/pyr53.cpp -o pyr53.o

pyr53: pyr53.o $(FSE_OBJS) src/pyr53_cli.cpp
	$(CXX) $(OPT) -std=c++17 -Iinclude -Isrc src/pyr53_cli.cpp pyr53.o $(FSE_OBJS) -o pyr53

test_roundtrip: pyr53.o $(FSE_OBJS) tests/test_roundtrip.cpp
	$(CXX) $(OPT) -std=c++17 -Iinclude tests/test_roundtrip.cpp pyr53.o $(FSE_OBJS) -o test_roundtrip

test: test_roundtrip
	./test_roundtrip

clean:
	rm -f pyr53 test_roundtrip pyr53.o $(FSE_OBJS)

.PHONY: all test clean
