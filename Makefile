CFLAGS ?= -O2 -Wall
litmus: litmus.c
	$(CC) $(CFLAGS) -o $@ $< -lpthread

# Both columns should print the same boundary_samples; only the unfenced one
# should report BAD > 0.
.PHONY: check
check: litmus
	@echo "== as GHC generates today (no acquire fence) =="
	@for i in 1 2 3 4 5; do ./litmus 10000000 0 20; done
	@echo "== with the acquire fence (dmb ishld) =="
	@for i in 1 2 3 4 5; do ./litmus 10000000 1 20; done

.PHONY: clean
clean:
	rm -f litmus
