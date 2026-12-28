# Host build of the desktop's drawing code: renders its screens to out/ and
# compares them with golden/. `make golden` takes the new ones over.
APP := ../../app/desktop
SRC := preview.c $(APP)/gfx.c $(APP)/desktop.c $(APP)/desktop_files.c $(APP)/desktop_config.c \
	$(APP)/assets_gen.c
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -Wno-format-truncation -std=gnu11 \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined

check: render
	python3 golden.py out golden

golden: render
	mkdir -p golden
	python3 golden.py --update out golden

render: preview
	rm -rf out
	mkdir out
	./preview frames/desktop.bin out

preview: $(SRC) $(wildcard $(APP)/*.h)
	$(CC) $(CFLAGS) -I$(APP) -o $@ $(SRC)

clean:
	rm -rf preview preview.dSYM out

.PHONY: check golden render clean
