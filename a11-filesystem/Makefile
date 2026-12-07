CC     = gcc
CFLAGS = -Wall -Wextra -O2

all: fs_test

fs_test: simplefs.c fs_test.c simplefs.h
	$(CC) $(CFLAGS) -o fs_test simplefs.c fs_test.c

run: fs_test
	./fs_test

output: fs_test
	./fs_test > fs_output.txt
	@echo "wrote fs_output.txt"

clean:
	rm -f fs_test fs_output.txt

.PHONY: all run output clean
