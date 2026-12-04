# Upstream Provenance: LwRB (MaJerle/lwrb)

`LwRB v3.3.0` is vendored under `vendor/lwrb/` with a direct source modification to support whole fixed-size record overwrite. The MIT license (`vendor/lwrb/LICENSE`) is unmodified.

## Upstream Pin

- **Repository:** https://github.com/MaJerle/lwrb
- **Version:** `v3.3.0`
- **Annotated tag object:** `cbdf22bebfd4473ad751e58aa6c4344e74fe241f`
- **Commit:** `413b7093dcad7a61b17992e19f4de46223b18c18`
- **Tag signature:** unsigned (not cryptographically verified)
- **Author / License:** Tilen MAJERLE / MIT

## File Mapping

| Local path | Upstream path (`413b7093dcad7a61b17992e19f4de46223b18c18`) | Status |
|---|---|---|
| `vendor/lwrb/lwrb.c` | `lwrb/src/lwrb/lwrb.c` | Unchanged |
| `vendor/lwrb/lwrb_ex.c` | `lwrb/src/lwrb/lwrb_ex.c` | Modified |
| `vendor/lwrb/include/lwrb/lwrb.h` | `lwrb/src/include/lwrb/lwrb.h` | Modified |
| `vendor/lwrb/LICENSE` | `LICENSE` | Unchanged |

## SHA-256 Checksums

Original upstream files:

```text
4ffae5cd0ce8b899048e7524a48812a4ec576d5871d8f058d06b7525be6d3564  lwrb.c
94e177953dfa49efaf9ab8be422f5e37a36c6ff21ed8e527db76cd0632788ed6  lwrb_ex.c
abcae81b4fcc1bb9a79fdfd0dfb5840780812a5dfb92cb9795c3a1c0b3d6a232  include/lwrb/lwrb.h
55e33e2cda820d1da251a22adfc517a7c8d51b3eeed58e6f5520b5de7c1ffb22  LICENSE
```

Vendored files after modification:

```text
4ffae5cd0ce8b899048e7524a48812a4ec576d5871d8f058d06b7525be6d3564  lwrb.c
96490dd72ba44ba75aaf64b3236604c7a26f910359cabdc2b87266d6f32f5791  lwrb_ex.c
a985784c52aff9631038036f337e5b86ca952bf4151df0e7616c12e373187a8b  include/lwrb/lwrb.h
55e33e2cda820d1da251a22adfc517a7c8d51b3eeed58e6f5520b5de7c1ffb22  LICENSE
```

## Summary of Changes

- **`lwrb_ex.c`:**
  - Refactored overwrite logic into one internal helper `lwrb_overwrite_units()` parameterized by unit size (bytes or fixed-size records). It retains whole newest units, evicts oldest stored units, and reports evicted and truncated counts separately.
  - Kept `lwrb_overwrite()` and `lwrb_move()` behind `LWRB_DEV` with original byte semantics.
  - Added `lwrb_overwrite_records()` returning `lwrb_record_overwrite_t` (`success`, `written_records`, `evicted_records`, `truncated_records`). Capacity is `floor((size - 1) / record_size)` records.
- **`include/lwrb/lwrb.h`:** Added `lwrb_record_overwrite_t` and `lwrb_overwrite_records()`. Existing declarations remain unchanged.
- **Concurrency note:** Overwrite is single-owner only. Upstream atomics do not synchronize read-modify-write overwrite across tasks.

## Baseline Failure Evidence

Fixture: 10-byte buffer, 4-byte records, 3 input records `A B C` (12 bytes).

- **Original byte overwrite:** Retains 9 bytes (`A B B B B C C C C`), corrupting record alignment with a stray prefix byte. The baseline check exits with code `2`.
- **Modified record overwrite:** Retains the 2 newest whole records `B C` (8 bytes) and returns `success = 1`, `evicted_records = 0`, `truncated_records = 1`.

## Reproduce and Diff

```sh
O=/tmp/lwrb-ref-original
mkdir -p "$O/include/lwrb"
B=https://raw.githubusercontent.com/MaJerle/lwrb/413b7093dcad7a61b17992e19f4de46223b18c18
curl -fsSL "$B/lwrb/src/lwrb/lwrb.c" -o "$O/lwrb.c"
curl -fsSL "$B/lwrb/src/lwrb/lwrb_ex.c" -o "$O/lwrb_ex.c"
curl -fsSL "$B/lwrb/src/include/lwrb/lwrb.h" -o "$O/include/lwrb/lwrb.h"
curl -fsSL "$B/LICENSE" -o "$O/LICENSE"
sha256sum "$O"/lwrb.c "$O"/lwrb_ex.c "$O"/include/lwrb/lwrb.h "$O"/LICENSE

mkdir -p /tmp/lwrb-ref-check
cc -std=c11 -Wall -Wextra -Werror -DLWRB_DEV -DBB_TEST_ORIGINAL \
  -I"$O/include" "$O/lwrb.c" "$O/lwrb_ex.c" components/blackbox_core/tests/test_lwrb.c \
  -o /tmp/lwrb-ref-check/original-policy
/tmp/lwrb-ref-check/original-policy; test $? -eq 2

cc -std=c11 -Wall -Wextra -Werror -Icomponents/blackbox_core/vendor/lwrb/include \
  components/blackbox_core/vendor/lwrb/lwrb.c components/blackbox_core/vendor/lwrb/lwrb_ex.c \
  components/blackbox_core/tests/test_lwrb.c -o /tmp/lwrb-ref-check/records
/tmp/lwrb-ref-check/records

cc -std=c11 -Wall -Wextra -Werror -DLWRB_DEV -Icomponents/blackbox_core/vendor/lwrb/include \
  components/blackbox_core/vendor/lwrb/lwrb.c components/blackbox_core/vendor/lwrb/lwrb_ex.c \
  components/blackbox_core/tests/test_lwrb.c -o /tmp/lwrb-ref-check/legacy
/tmp/lwrb-ref-check/legacy

diff -u "$O/include/lwrb/lwrb.h" components/blackbox_core/vendor/lwrb/include/lwrb/lwrb.h
diff -u "$O/lwrb_ex.c" components/blackbox_core/vendor/lwrb/lwrb_ex.c
diff -q "$O/lwrb.c" components/blackbox_core/vendor/lwrb/lwrb.c
diff -q "$O/LICENSE" components/blackbox_core/vendor/lwrb/LICENSE
```
