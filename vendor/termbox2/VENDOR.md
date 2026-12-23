# termbox2 (vendored)

Single-header terminal UI library used by `atui`.

- Upstream: https://github.com/termbox/termbox2
- Source: upstream termbox2 snapshot
- Copied: 2026-11-15
- License: MIT, see `LICENSE`
- `termbox2.h` sha256:
  `e019abb9c154587be9122bff2f4aefd5db9d6783e6712a6f129914b848cc3d2a`
- `LICENSE` sha256:
  `de32c2a6efe313c76fb56692a54a8b544ed31cc9ca04a052e134844740a0bb1e`

Build uses it as a single header:

```c
#define TB_IMPL
#include "termbox2.h"
```

Do not edit the vendored header unless you also record why. Update the hashes
above when replacing it.
