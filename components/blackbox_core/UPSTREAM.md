# Upstream: LwRB (MaJerle/lwrb)

Vendored so the embedded-host course project has an attributable third-party
source change. The library itself remains MIT-licensed; only the two files listed
as modified below differ from the pin.

## Pin

- Repository: https://github.com/MaJerle/lwrb
- Version: **v3.3.0**
- Annotated tag object: `cbdf22bebfd4473ad751e58aa6c4344e74fe241f`
- Resolved source commit: `413b7093dcad7a61b17992e19f4de46223b18c18`
- Tag date: 2026-08-13; tag signature status: **unsigned** (GitHub `verified: false`);
  not cryptographically verified.
- Author: Tilen MAJERLE. License: MIT (`LICENSE`, unmodified).

## Local mapping

| Local path | Pinned source |
|---|---|
| `vendor/lwrb/lwrb.c` | `https://raw.githubusercontent.com/MaJerle/lwrb/413b7093dcad7a61b17992e19f4de46223b18c18/lwrb/src/lwrb/lwrb.c` |
| `vendor/lwrb/lwrb_ex.c` | `.../lwrb/src/lwrb/lwrb_ex.c` |
| `vendor/lwrb/include/lwrb/lwrb.h` | `.../lwrb/src/include/lwrb/lwrb.h` |
| `vendor/lwrb/LICENSE` | `.../LICENSE` |

## Hashes

Original files (recorded before any edit):

```
4ffae5cd0ce8b899048e7524a48812a4ec576d5871d8f058d06b7525be6d3564  lwrb.c
94e177953dfa49efaf9ab8be422f5e37a36c6ff21ed8e527db76cd0632788ed6  lwrb_ex.c
abcae81b4fcc1bb9a79fdfd0dfb5840780812a5dfb92cb9795c3a1c0b3d6a232  include/lwrb/lwrb.h
55e33e2cda820d1da251a22adfc517a7c8d51b3eeed58e6f5520b5de7c1ffb22  LICENSE
```

Vendored files after the modification:

```
4ffae5cd0ce8b899048e7524a48812a4ec576d5871d8f058d06b7525be6d3564  lwrb.c              (unchanged)
96490dd72ba44ba75aaf64b3236604c7a26f910359cabdc2b87266d6f32f5791  lwrb_ex.c           (modified)
a985784c52aff9631038036f337e5b86ca952bf4151df0e7616c12e373187a8b  include/lwrb/lwrb.h (modified)
55e33e2cda820d1da251a22adfc517a7c8d51b3eeed58e6f5520b5de7c1ffb22  LICENSE             (unchanged)
```

## What changed

`lwrb_ex.c`:

- The overwrite algorithm is refactored into one private implementation,
  `lwrb_overwrite_units`, parameterized by unit size (bytes or records). It
  retains only whole newest units, discards the oldest stored units to make room,
  and reports displaced units and oversized-input truncation separately.
- `lwrb_overwrite` (legacy byte API) still delegates to that shared
  implementation with unit size 1 and returns the input length as before. It
  keeps its original `LWRB_DEV` gate; so does `lwrb_move`.
- New default-available API `lwrb_overwrite_records` validates the ring,
  record size/count, occupancy alignment, index range, capacity, address spans
  and aliasing before mutating anything, then uses the shared implementation.
  `lwrb_record_overwrite_t` returns `success`, `written_records`,
  `evicted_records` and `truncated_records` by value. Capacity is
  `floor((size - 1) / record_size)` records.

`include/lwrb/lwrb.h`: added the result type and the record-API declaration.
No original declaration, type or macro was changed.

Unmodified: `lwrb.c` (all original byte/atomic ring behavior) and `LICENSE`.

The modification does not make overwrite safe for concurrent callers; the
upstream atomics do not extend to read-modify-write overwrite. The core uses it
from one owner only.

## Baseline evidence

Fixture: 10-byte backing, 4-byte records, three input records `A B C`
(12 bytes).

- Original byte policy: keeps 9 bytes `A B B B B C C C C` — one stray prefix byte
  of record A, so record boundaries are wrong. The test prints this and exits 2.
- Modified record policy: keeps the newest two whole records `B C` (8 bytes),
  reports `truncated_records = 1`, `evicted_records = 0`, `success = 1`.

## Reproducing

Fetch the four originals into a private temporary directory (no second upstream
tree is kept in this repository):

```sh
O=/tmp/opencode/blackbox-core-original
mkdir -p "$O/include/lwrb"
B=https://raw.githubusercontent.com/MaJerle/lwrb/413b7093dcad7a61b17992e19f4de46223b18c18
curl -fsSL "$B/lwrb/src/lwrb/lwrb.c" -o "$O/lwrb.c"
curl -fsSL "$B/lwrb/src/lwrb/lwrb_ex.c" -o "$O/lwrb_ex.c"
curl -fsSL "$B/lwrb/src/include/lwrb/lwrb.h" -o "$O/include/lwrb/lwrb.h"
curl -fsSL "$B/LICENSE" -o "$O/LICENSE"
sha256sum "$O"/lwrb.c "$O"/lwrb_ex.c "$O"/include/lwrb/lwrb.h "$O"/LICENSE
```

Baseline (expected failure, exit code 2), modified record policy, and legacy
regressions:

```sh
mkdir -p /tmp/opencode/blackbox-core-step1
cc -std=c11 -Wall -Wextra -Werror -DLWRB_DEV -DBB_TEST_ORIGINAL \
  -I"$O/include" "$O/lwrb.c" "$O/lwrb_ex.c" components/blackbox_core/tests/test_lwrb.c \
  -o /tmp/opencode/blackbox-core-step1/original-policy
/tmp/opencode/blackbox-core-step1/original-policy; test $? -eq 2

cc -std=c11 -Wall -Wextra -Werror -Icomponents/blackbox_core/vendor/lwrb/include \
  components/blackbox_core/vendor/lwrb/lwrb.c components/blackbox_core/vendor/lwrb/lwrb_ex.c \
  components/blackbox_core/tests/test_lwrb.c -o /tmp/opencode/blackbox-core-step1/records
/tmp/opencode/blackbox-core-step1/records

cc -std=c11 -Wall -Wextra -Werror -DLWRB_DEV -Icomponents/blackbox_core/vendor/lwrb/include \
  components/blackbox_core/vendor/lwrb/lwrb.c components/blackbox_core/vendor/lwrb/lwrb_ex.c \
  components/blackbox_core/tests/test_lwrb.c -o /tmp/opencode/blackbox-core-step1/legacy
/tmp/opencode/blackbox-core-step1/legacy
```

Diff against the originals (exit 1 is expected only for the two modified files):

```sh
diff -u "$O/include/lwrb/lwrb.h" components/blackbox_core/vendor/lwrb/include/lwrb/lwrb.h
diff -u "$O/lwrb_ex.c" components/blackbox_core/vendor/lwrb/lwrb_ex.c
diff -q "$O/lwrb.c" components/blackbox_core/vendor/lwrb/lwrb.c
diff -q "$O/LICENSE" components/blackbox_core/vendor/lwrb/LICENSE
```

## Academic note

The change modifies the actual upstream eviction/truncation algorithm and its
counting contract, not a wrapper around untouched APIs. Lecturer acceptance of
this modification as the required third-party contribution is still pending and
is not implied by the code or tests.
