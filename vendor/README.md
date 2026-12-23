# vendor

Third-party code that the build actually uses. Everything here is a real file,
not a symlink, so the project remains buildable when copied to git or archived.

Current contents:

- `termbox2/` - single-header terminal UI library (MIT), used by `atui`.
  See `termbox2/VENDOR.md` for source, date, and SHA-256 hashes.
- `nuklear/` - UI toolkit and X11 software backend (MIT/public domain),
  used by the optional `agui`; includes Roboto-Regular.ttf (Apache-2.0).
  See `nuklear/VENDOR.md` for source, patches, and hashes.

Rules:

- Add a new dependency here only if the build really uses it.
- Keep the upstream license and a short provenance note with hashes.
- Vendored files are self-contained; no external development tree is needed.
