# Frozen machteld runtime

`machteld.exe` is a byte-for-byte snapshot of `build/machteld.exe` taken before
the `run_probe` apparatus was built or any subject was run.

- machteld version: `0.2.1`
- SHA-256: `9f222f33b257849ad9ae11a9a4b97752cac4e8d5d6b7ccc9820563d31380ce51`
- size: 10,512,552 bytes
- platform: Windows x86-64

The nested experiment `.gitignore` explicitly re-includes this executable
despite the repository-wide `*.exe` rule. Every check
verified its hash, and it was copied into the final result bundle. The executable
itself is not in this repository's history, because it names folders of the PC
that built it. The SHA-256 above identifies it.
