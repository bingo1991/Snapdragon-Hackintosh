# Notes for contributors and AI assistants

Read in this order: `README.md` (or `README.zh-CN.md` / `README.zh-TW.md`), then `docs/<lang>/architecture.md`, `docs/<lang>/install.md`, `docs/<lang>/benchmarks.md`, and `CONTRIBUTING.md`.

Multi-agent collaboration: read `../co-work/AGENTS.md` (rules), `../co-work/SHIFTS.md` (main-agent rotation/handoff), `../co-work/PROGRESS.md` (state), `../co-work/TASKS.md` (task board) and the repository `tools/macos/checklist.md` (P0–P3 priorities). Record every change as a `CW-NNNN` entry in `../co-work/log/` and index it in `../co-work/CHANGELOG.md`.

Rules:
1. Never write firmware partitions; never change BootOrder (use one-shot `BootNext`); keep the Windows and Linux fallback entries. Back up the ESP and GPT before touching them.
2. Never commit `config/machine.env`, serial numbers, UUIDs, passwords, keys, private IPs or personal paths.
3. Clean room: Linux / Windows drivers and ACPI tables are specifications only; keep MIT/BSD/APSL headers; GPL stays in separate components; never commit Apple or vendor files.
4. Mark claims as measured / upstream docs / inferred. Every PR carries before/after benchmarks measured as in `docs/<lang>/benchmarks.md`.
5. Docs come in three languages (zh-CN, zh-TW, en); keep them in sync.
