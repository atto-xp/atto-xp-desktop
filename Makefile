CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -pedantic
.PHONY: test clean
test:
	mkdir -p .build
	$(CC) $(CFLAGS) native/desktop_preflight.c tests/desktop_preflight_test.c -o .build/test_desktop
	.build/test_desktop
clean:
	rm -rf .build
