# Test del motore granulare su PC (Linux/macOS): make test
CC ?= cc
ENGINE = ../app/granular
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Wno-double-promotion -D_DEFAULT_SOURCE -I$(ENGINE)
SRC = $(ENGINE)/ge_util.c $(ENGINE)/mosaic.c $(ENGINE)/material.c $(ENGINE)/fx.c \
      $(ENGINE)/mod.c $(ENGINE)/seq.c $(ENGINE)/preset.c $(ENGINE)/track.c
TESTS = unit_tests fx_tests mod_tests seq_tests preset_tests

all: $(TESTS) render_tests

%: %.c $(SRC) $(ENGINE)/*.h
	$(CC) $(CFLAGS) -o $@ $< $(SRC) -lm

test: $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done

render: render_tests
	mkdir -p out && ./render_tests

clean:
	rm -rf $(TESTS) render_tests out

.PHONY: all test render clean
