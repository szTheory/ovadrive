# Disc Record

**Status:** implemented by Phase 21 plan 21-04.

`tools/disc-record.c` is a private-run tool that admits one `.cue` supplied at
run time and reads its first data track at the absolute start, then prints one
counts-only JSON line. It is a separate record from any boot attempt: the tool
creates no machine, runs no guest code and claims no screen.

The synthetic matrix in `tests/disc_record_witness.sh` proves the record logic
publicly. The private staged record is written under `.local/` and is never
tracked, packaged or quoted.

## The one-line record

The record has exactly six fields and a single bucket string:

```
{"admitted":true,"data_read":true,"magic_match":true,"start_nonzero":true,"count_in_range":true,"sectors_bucket":"10000+"}
```

| Field | Meaning |
|-------|---------|
| `admitted` | The cue was admitted and its first data track selected. |
| `data_read` | Both the magic sector and the header sector read successfully. |
| `magic_match` | The first 16 user bytes at the track's absolute start equal `PC-FX:Hu_CD-ROM ` (trailing space). |
| `start_nonzero` | The selected data track's absolute start LBA is greater than zero. |
| `count_in_range` | The header's `start` field at user +32 is at most the track's user-sector count and its `count` field at user +36 is positive and fits in the remaining sectors, all in `uint64_t`. |
| `sectors_bucket` | A bucketed user-sector count for the selected data track. |

No title, path, digest, exact sector count or guest value appears in the record.
The only count-like value is the bucket string.

## Bucket boundaries

| Bucket | User sectors |
|--------|--------------|
| `0` | zero |
| `1-99` | 1 to 99 |
| `100-999` | 100 to 999 |
| `1000-9999` | 1,000 to 9,999 |
| `10000+` | 10,000 or more |
| `none` | the cue was refused, so no track was selected |

The bucket is the only sector information in the record; the exact count is
never printed.

## Private-run rule

The cue path is resolved at run time from the private authority record and
passed as the tool's single argument. The tool never prints the argument, a
path, a title, a digest, an exact sector count or a guest value. The record is
written under `.local/`, which is git-ignored, and `tests/retail_private_scan.sh`
fails the gate if a private title, image directory or image digest reaches a
tracked file.

The tool is built to a private executable under `.local/` and invoked from
there; `tools/disc-record.c` is a source, not a committed binary.

## Separate-from-boot rule

The record is admission and data-read only. The tool does not construct a
machine, reset the CPU, run firmware, execute guest code, produce a frame or
audio, or claim a boot. A later boot attempt is a separate result with its own
evidence; this record neither substitutes for it nor depends on it.

## Admitted-with-failed-read rule

`data_read` is true only when both the magic sector (at the absolute start) and
the header sector (at the next LBA) read successfully. An admitted cue whose
data read fails therefore reports `data_read: false`; it is never a partial
success.

A data track with exactly one user sector has no header sector to read, so an
admitted one-sector track reports `magic_match: true` with `data_read: false`.
The `record-one-sector` matrix fixture pins this rule, and
`record-count-out-of-range` pins a header whose count exceeds the remaining
sectors (`count_in_range: false` with `data_read: true`).

## Exit status

| Status | Meaning |
|--------|---------|
| 0 | admitted and the data read succeeded (`admitted && data_read`) |
| 1 | admitted but the data read failed (`admitted && !data_read`) |
| 2 | the cue was refused |

A refused cue prints the all-false record with `"sectors_bucket":"none"` and
exits 2.

## Canonical gate

The `disc-record` stage builds the tool and runs the synthetic harness on the
authored matrix; the `sanitized-disc-record` block runs the same harness under
ASan/UBSan. Both are recorded in `tests/gate-passes.txt`.
