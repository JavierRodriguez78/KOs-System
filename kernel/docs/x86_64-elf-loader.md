# Static ELF64 user loader and minimal SDK (#386)

The loader implemented in #640 is consolidated with the full ELF64
migration. See [x86_64-elf.md](x86_64-elf.md) for the current design,
supported formats, SDK and test commands.

The previously integrated SPAWN IDs 7 and 8, `kos64_write` and
`kos64_yield` remain available. The original fixtures continue to
exercise initialized data, BSS, process fault isolation and exit status
37. The loader's mapping and allocation-failure rollback tests remain
in `elf64_loader_tests`, and the parser is shared with `elf64_tests`.
