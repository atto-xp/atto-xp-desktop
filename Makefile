CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -pedantic
.PHONY: test clean
test:
	mkdir -p .build
	$(CC) $(CFLAGS) native/desktop_preflight.c tests/desktop_preflight_test.c -o .build/test_desktop
	.build/test_desktop
	$(CC) $(CFLAGS) -pthread native/desktop_preflight.c native/desktop_counter.c tests/desktop_counter_test.c -o .build/test_counter
	.build/test_counter
clean:
	rm -rf .build
