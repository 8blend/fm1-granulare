#!/bin/sh
# Compila il motore granulare in WebAssembly e crea il simulatore (una pagina HTML).
# Serve clang con il target wasm32 e wasm-ld.
set -e
cd "$(dirname "$0")"
E=../../app/granular
clang --target=wasm32 -O2 -std=c99 -nostdlib -ffreestanding -Ishim -I$E -fvisibility=hidden \
  -fno-builtin-memset -fno-builtin-memcpy -Wall -Wextra -Wno-unused-parameter \
  -Wl,--no-entry -Wl,--export-dynamic -Wl,--initial-memory=8388608 -Wl,-z,stack-size=262144 \
  -o engine.wasm sim_api.c shim/libc_min.c $E/ge_util.c $E/mosaic.c $E/material.c $E/fx.c \
  $E/mod.c $E/seq.c $E/preset.c $E/track.c
python3 - <<'EOF'
import base64
t = open('sim_template.html', encoding='utf-8').read()
b = base64.b64encode(open('engine.wasm', 'rb').read()).decode()
open('simulatore_fm1_granulare.html', 'w', encoding='utf-8').write(t.replace('__WASM_B64__', b))
print('simulatore_fm1_granulare.html')
EOF
