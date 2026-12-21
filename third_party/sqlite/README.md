# SQLite 3.55.0

`sqlite3.c` and `sqlite3.h` are generated from the [official source tree](https://www.sqlite.org/2026/sqlite-src-3550000.zip) with [options.txt](options.txt). SQLite is [in the public domain](https://www.sqlite.org/copyright.html). Normal builds use the checked-in files offline.

The source archive's SHA3-256 digest is `1f452f4ec87773effe57e6cb21a437383b90837d4ad68873de3cecca3c193f0f`.

The private workspace engine retains thread safety, WAL, online backup, triggers, constraints and integrity checks. FeatherJson handles JSON and the workspace binds whole BLOBs. Queries use explicit indexes and primary keys. The build omits unused SQL features including window functions, common table expressions, date functions, ANALYZE, REINDEX and EXPLAIN. Review the options before introducing new SQL, indexes or schema migrations.

## Regenerating the amalgamation

Regenerate both files after changing SQLite or its [compile options](https://www.sqlite.org/compile.html). Lemon, the keyword generator and the C compiler must use the same omission flags. Verify the source archive against the [published digest](https://www.sqlite.org/download.html) and extract it under `build`. Run in an x64 VS developer PowerShell from the repository root with a fresh output directory. Adjust the path to Tcl 8.6 as needed, using a path without spaces.

```powershell
$opts = (Get-Content third_party/sqlite/options.txt | ForEach-Object { "-D$_" }) -join ' '
$tcl = 'C:\Progra~1\Git\mingw64\bin\tclsh.exe'
New-Item -ItemType Directory build/sqlite-gen -ErrorAction Stop | Out-Null
Push-Location build/sqlite-gen
try {
    $src = '..\sqlite-src-3550000'
    nmake /nologo /f "$src\Makefile.msc" "TOP=$src" "OPTS=$opts" "WITHOUT_JIMSH=1" "TCLSH_CMD=$tcl" "OPT_FEATURE_FLAGS=" "EXT_FEATURE_FLAGS=" "REQ_FEATURE_FLAGS=" sqlite3.c
    if ($LASTEXITCODE -ne 0) { throw 'SQLite generation failed' }
    Copy-Item sqlite3.c,sqlite3.h ../../third_party/sqlite/
} finally {
    Pop-Location
}
```

Review the generated diff, update the version and digest above, then run both Debug and Release test suites. Check that workspaces round-trip between the previous release and the new build.
