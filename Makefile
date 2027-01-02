CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -pedantic
.PHONY: test clean llvm-bridge
test:
	mkdir -p .build
	$(CC) $(CFLAGS) native/desktop_preflight.c tests/desktop_preflight_test.c -o .build/test_desktop
	.build/test_desktop
	$(CC) $(CFLAGS) -pthread native/desktop_preflight.c native/desktop_counter.c tests/desktop_counter_test.c -o .build/test_counter
	.build/test_counter
	$(CC) $(CFLAGS) -pthread tests/drain_epoch_test.c -o .build/test_drain_epoch
	.build/test_drain_epoch
llvm-bridge:
	mkdir -p .build
	clang -Wno-override-module -x ir tests/desktop_llvm_guest.ll -x c native/desktop_preflight.c native/desktop_counter.c native/desktop_llvm_entry.c -pthread -o .build/desktop_llvm_guest
	@.build/desktop_llvm_guest; code=$$?; test $$code = 42 || { echo "exit code $$code, not 42" >&2; exit 1; }
	@echo 'ATTOXP_DESKTOP_LLVM_LINKED_GUEST=42'
clean:
	rm -rf .build
