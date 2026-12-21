# SQLite 3.55.0

`sqlite3.c` and `sqlite3.h` are unmodified files from the [official amalgamation archive](https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip). SQLite is [in the public domain](https://www.sqlite.org/copyright.html).

The archive's SHA3-256 digest is `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214`.

The `FeatherSQLite` target is private to the workspace and its tests. It retains thread safety, WAL, online backup, triggers and integrity checks. FeatherJson handles JSON text, and each file connection has its own cache. The build omits SQLite's JSON SQL functions, shared cache, database serialization, extension loading and unused metadata, diagnostic and callback APIs. See `CMakeLists.txt` for the exact definitions.

When updating SQLite, verify the new archive against the [published digest](https://www.sqlite.org/download.html), replace both files together and update this record. Review the [compile options](https://www.sqlite.org/compile.html) against the new amalgamation before running both Debug and Release suites. Some omission flags depend on generated parser tables. Recheck the options if the workspace starts using additional SQL features.
