# nuklear (vendored)

- Upstream: https://github.com/Immediate-Mode-UI/Nuklear
- Snapshot: commit `6b9f937475db9280d966f44f469bc80191b5092a`,
  2019-12-02 ("Preserve old nuklear version")
- License: MIT or public domain, see `LICENSE`.
- Backend: `demo/x11_rawfb` (X11/XShm software rasterizer, no OpenGL).

Files:

| file | purpose |
|---|---|
| `nuklear.h` | single-header UI library (unmodified) |
| `nuklear_rawfb.h` | software framebuffer rasterizer |
| `nuklear_xlib.h` | X11/XShm framebuffer backend |
| `Roboto-Regular.ttf` | UI font, Cyrillic + punctuation |
| `LICENSE` | nuklear license |
| `FONT-LICENSE` | Apache License 2.0 for Roboto-Regular.ttf |

Local patches:

- `nuklear_xlib.h`: fixed image teardown for XShm and malloc fallback
  (`XDestroyImage` must not free the shared-memory pointer).
- `nuklear_rawfb.h`: unsigned shifts in `nk_rawfb_color2int`; free the
  default font atlas in `nk_rawfb_shutdown`.
- `agui` replaces the built-in ASCII font with a baked Roboto atlas
  (Latin + Cyrillic + general punctuation).

SHA-256:

```
6f38013aca93fc3fbfd81539316c0ae550e8f15b3be92d8405af51baee01030b  nuklear.h
31f3c3af1dd70c83a278d439ebe8f5d78fac64d8aeda2f49c632117d39cede02  nuklear_rawfb.h
f0429b546c31ddcbdc5d6d75d1530dd694ff4872cb11e36ee7aab65a8878267b  nuklear_xlib.h
b2efabca5ea4bc56eea829713706b5cd0788b82aca153bd4adde9b1573933b4f  Roboto-Regular.ttf
7575b17b315ac28d4aafda3189c0f22cf11292979e032a2a0c49ede985520e22  LICENSE
cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30  FONT-LICENSE
```
