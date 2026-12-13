# DocuVault

A native Omarchy desktop app (C++ & Qt Quick) that converts **PDFs**, **DRM-free EPUB eBooks**, **HTML pages / URLs**, and **Markdown** files into a linked, searchable Obsidian vault (**DocVaultOmarchy**) powered by your local OpenAI-compatible LLM (such as Unsloth's `llama-server`).

## Features

- **Multi-format ingestion:** Point at a folder (recursive), a single file, or a URL (with optional 1-level shallow crawl) for **PDF**, **DRM-free EPUB**, **HTML**, and **Markdown**.
- **Per-page hybrid PDF extraction:** Direct extraction via `pdftotext` with automatic garbage-text detection (missing font CMaps, `(cid:NNN)`, corrupt glyphs, broken spacing, scanned pages) and per-page OCR fallback to your local **Vision LLM** or **Tesseract**.
- **DRM-free EPUB eBooks:** Unpacks EPUB metadata (`title`, `author`, `date`), extracts the real book cover image, converts spine XHTML chapters to clean Markdown with chapter headings, and cleanly rejects DRM-encrypted files.
- **Front-page cover images:** Every Obsidian note opens with a cover image (`![[assets/covers/<slug>.png|640]]`): PDF page 1, EPUB cover, headless Chromium screenshot for HTML/URLs (with `og:image` fallback), or a clean typographic cover card.
- **Controlled + evolving LLM tagging:** Passes existing vault tags to your local OpenAI-compatible LLM so it reuses canonical `kebab-case` tags and extracts title, author, date, and summary into YAML frontmatter.
- **Obsidian Index & Link Tree:**
  - `Index.md` — Markdown table with cover thumbnail, wikilinked title, author, and tags.
  - `DocVault.base` — Native Obsidian Bases gallery cards and table view.
  - Intra-file Table of Contents (`[[#Heading]]`), per-topic Maps of Content (`topics/<tag>.md`), and `## Related Documents` wikilinks.
- **Two-tier deduplication:** Exact SHA-256 content hash & canonical URL check (auto-skip) plus title/embedding near-duplicate flagging.
- **Hybrid Search & Ask LLM:** SQLite FTS5 (BM25) + local CPU vector embeddings merged via Reciprocal Rank Fusion (RRF), plus grounded RAG Q&A citing `[[slug]]`.
- **Native Omarchy integration:** Follows the Omarchy theme (light/dark, accent, Hyprland rounding) and language live, uses the xdg-desktop-portal file chooser, and includes headless CLI subcommands.

## Keyboard Shortcuts

| Key | Action |
| :--- | :--- |
| `F` | Ingest folder (PDF, EPUB, HTML, Markdown) |
| `I` | Ingest single file |
| `U` | Ingest URL (with optional shallow crawl & force overwrite) |
| `/` | Hybrid search & Ask LLM |
| `R` | Rebuild link tree, Topic MOCs, `Index.md`, and `DocVault.base` |
| `S` | Settings (Vault path, Unsloth URL, API key, Model ID) |
| `Up` / `Down` | Navigate documents |
| `?` | Toggle keyboard shortcuts overlay |
| `Q` | Quit |

## Headless CLI

```bash
docuvault status
docuvault ingest /path/to/docs
docuvault ingest https://example.com/article --crawl
docuvault search "wayland hyprland"
docuvault ask "Summarize what my vault says about monitors"
docuvault rebuild
```

## Build, Test & Install

```bash
./bin/build
./bin/test
cmake --install build --prefix ~/.local
```

Configuration is stored in `~/.config/docuvault/config.toml` (editable from Settings inside the app with `S`).
