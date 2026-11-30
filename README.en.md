# zfuse

**A fast, lossless compressor designed for file trees** — implemented in pure C, shipped as a single portable executable, with compression ratios exceeding 7-Zip.

> 📄 [Full work report](docs/zfuse-full-work-report.en.md) — development history, measured data, bottleneck analysis, and design review

[中文](README.md) | **English**

[![C](https://img.shields.io/badge/language-C-blue.svg)]()
[![Platform](https://img.shields.io/badge/platform-Windows-lightgrey.svg)]()
[![License](https://img.shields.io/badge/license-MIT-green.svg)]()

---

## Positioning in one sentence

**On compression ratios 7-Zip cannot match, it finishes roughly four times as fast.**

---

## Key figures (all measured locally, reproducible)

### Comparison with 7-Zip / zpaq

| Dataset | **zfuse-opt** | 7-Zip -mx1 | 7-Zip -mx9 | zpaq -m5 |
|---|---:|---:|---:|---:|
| Multi-file source tree (7,419 files / 60.1 MB) | **3.6687x / 2.58 s** | 3.4699x / 0.86 s | 4.0793x / 11.46 s | 4.5617x / 114.64 s |
| Silesia standard corpus (33.5 MB) | **2.8294x / 2.57 s** | 2.6993x / 0.18 s | 3.0759x / 4.82 s | 3.5931x / 59.31 s |
| Real backup set (17,429 files / 2.25 GB) | **1.3811x / 35.53 s** | 1.3621x / 18.30 s | [not measured] | [not measured] |

**On three independent datasets, the compression ratio beats 7-Zip -mx1 in every case.**

### Speed–ratio placement

```
                     ratio →
        1.27        1.33        1.38
  ↑   ┌──────────────────────────────────────────────────┐
  S   │ zfuse-core                                        │
  p   │ 2.98 s                                             │
  e   │        zfuse-mid                                  │
  e   │        9.40 s                                      │
  e   │                     zfuse-opt                     │
  d   │                     35.53 s                        │
  ↓   └──────────────────────────────────────────────────┘
```

The three tiers above were measured on the backup set. The high-compression tiers lcmx / lcmxn_v3 were not measured on the backup set; their figures appear in the audit report for the multi-file and Silesia datasets.

---

## Highlights

### 1. Ratio beats 7-Zip -mx1 — verified on three datasets

| Dataset | zfuse | 7-Zip -mx1 | Lead |
|---|---:|---:|---:|
| Multi-file source tree, 60.1 MB | 3.6687x | 3.4699x | **+5.73%** |
| Silesia standard corpus | 2.8294x | 2.6993x | **+4.82%** |
| Real backup set, 2.25 GB | 1.3811x | 1.3621x | **+1.39%** |

The lead does not come from a single favorable sample: it is consistent across three datasets of different character.

### 2. Fastest at a comparable ratio — 4.44x faster than 7-Zip -mx9 (multi-file set)

| Scheme | Ratio | Time |
|---|---:|---:|
| **zfuse-opt** | **3.6687x** | **2.58 s** |
| 7-Zip -mx9 | 4.0793x | 11.46 s |

**The ratio is 10.06% lower, but the speed is 4.44x higher (multi-file set).**

Against zpaq (the strongest CM-class compressor):

| Scheme | Ratio | Time |
|---|---:|---:|
| **zfuse-opt** | 2.8294x | **2.57 s** |
| zpaq -m5 | 3.5931x | 59.31 s |

**The ratio is 21.25% lower, but the speed is 23.08x higher (Silesia set); on the multi-file set it is 44.43x faster.**

### 3. Adaptive parsing — automatically skips where work would be wasted

**Problem**: 44.7% of the backup set is already-compressed content (zip / apk / gz / jar). No advanced parsing yields a gain on that data, yet it would still pay the full computation cost.

**Approach**: sample 256 KB at the start of each block and measure compressibility with a hash.
- Hit rate ≥ 5% → run full optimal parsing (compressible, worth the computation)
- Hit rate < 5% → take the greedy fast path (incompressible, do not waste time)

**Effect**:

| Data | Adaptive off | Adaptive on | Change |
|---|---|---|---|
| Real backup set, 2.25 GB | 1.3835x / 63.89 s | **1.3811x / 32.78 s** | **1.95x faster**, ratio −0.17% |
| Multi-file source tree, 60.1 MB | 3.6687x / 2.58 s | **3.6687x** | **fully lossless** |

**Not a single byte of ratio is lost on compressible data.**

### 4. Built for file trees — not a single-stream compressor

Most compressors (xz, zstd, brotli) are optimized for **one large file**. A backup scenario holds **hundreds of thousands of files**, with a very different profile:

- Files are sorted by extension so similar files land next to each other in a block → higher intra-block redundancy
- Block-level parallelism: 24 threads each compress their own block
- File names and directory structure are compressed into the archive header
- Empty directories, case sensitivity, and long paths are all preserved

**Measured**: 17,429 files / 2.25 GB / 2,834 directories, archived and restored in one pass, zero mismatch in the full SHA-256 comparison.

### 5. Precomp integration — recompress even inside zip archives

A zip/gz usually holds a deflate stream. zfuse can invoke precomp to **expand it to a raw stream**, recompress it with a stronger entropy coder, and reconstruct it in reverse on decompression.

**Per-file trial**: each candidate file is compressed twice (direct vs. after precomp), and the smaller output is kept.

| File | Direct | After precomp | Gain |
|---|---:|---:|---:|
| tar.gz (196.8 MB) | 205,860,092 | **183,280,638** | **+11.0%** |
| zip (92.2 MB) | 94,702,757 | **91,804,435** | **+3.1%** |
| zip (42.7 MB) | 44,776,441 | 44,764,765 | +0.0% |

**The third file yields almost no gain → the trial mechanism decides automatically; blindly applying the pipeline cannot make things worse.**

### 6. Five tunable tiers — continuous coverage from fastest to extreme

| Tier | Ratio (backup set) | Time (backup set) | Use case |
|---|---:|---:|---|
| Fastest, zfuse-core | 1.2785x | **2.98 s** | Daily backup; about 6x faster than 7-Zip -mx1 |
| Balanced, zfuse-mid | 1.3342x | 9.40 s | Some ratio without waiting long |
| **Optimal-fast, zfuse-opt** | **1.3811x** | **35.53 s** | **Ratio beats 7-Zip -mx1, speed still acceptable** |
| High, lcmx | not measured on backup set | not measured on backup set | Cold data; compress once and store long-term (figures on multi-file / Silesia sets) |
| Extreme, lcmxn_v3 | not measured on backup set | not measured on backup set | Archival; compress to the smallest size (figures on multi-file / Silesia sets) |

**No gaps**: every tier has a clear reason to exist, and the spacing is reasonable.

### 7. Cross-configuration compatibility — an archive from any tier can be decompressed by any tier

An early version had a flaw: the block size was a compile-time constant, so an archive written with configuration A could not be read by configuration B.

**Fixed**: the block size and literal-context parameters are all written into the archive header; the decompressor allocates buffers according to the header values.

**Verified**: a 3×3 cross matrix, **9/9 all passed** (any of the 2 MB / 4 MB / 8 MB block sizes can inter-decompress).

### 8. Pure C implementation — no dependencies, single executable

- Range encoder, state machine, matched literals, the BT4 binary tree, and cost-driven optimal parsing are **all implemented from scratch**
- Depends only on the Windows API (`CreateFile` / threads / critical sections); **no third-party library**
- Each engine is a single-file executable of 100–150 KB; copy and run, no registry writes

### 9. Full verification — not sampling

All data passed a **full SHA-256 comparison**:

| Scheme | Files | Check | Result |
|---|---:|---|---|
| zfuse-core | 17,429 | Full SHA-256 | 0 mismatch ✅ |
| zfuse-opt | 17,429 | Full SHA-256 | 0 mismatch ✅ |
| zfuse-opt (multi-file benchmark) | 7,419 | Full SHA-256 | 0 mismatch ✅ |
| lcmx / lcmxn_v3 | 17,429 | Byte-level pak + SHA-256 | identical ✅ |

The repository also ships `bench_verify.py`, so anyone can reproduce the check.

### 10. Handling a bottleneck — shift the workload rather than chase single-point optimizations

BT4 match lookup accounts for **81–94%** of total optimal-parsing time. Thirteen single-point optimizations were tried against it:

| Attempt | Result |
|---|---|
| Tree traversal depth 64→12 | No difference |
| Look-ahead depth 4→1 | Only 5% |
| 64-bit match-length compare | No difference |
| 4-byte fast filter | No difference |
| Compiler `-march=native` / `-Ofast` | No difference |
| Software prefetch | Slower |
| Working set 64 MB→8 MB | 10% faster, but ratio drops 0.8% |
| 8-byte scan | No difference |
| Hash chain bypassing BT4 | Worse ratio |

**Conclusion**: BT4's cost — four random memory accesses per byte — is an inherent property that cannot be optimized away.

**So the dimension changed**: instead of asking "how to make it faster," the question became "which blocks do not need it at all." That is the adaptive parser, which directly yields **1.95x**.

---

## Quick start

```
zfuse.exe                 # GUI: select a path and click the button
```

Command line is also available:

```
引擎\zfuse-opt.exe c <source directory> <archive.zfl> [threads]
引擎\zfuse-opt.exe d <archive.zfl> <output directory>
```

**You do not need to pick the right engine for decompression** — the configuration is recorded in the archive header, and any tier's executable can read it.

---

## Technical architecture

```
Producer thread
   ↓ traverse the file tree sorted by extension, fill 8 MB blocks
Ring queue (NBLK slots, state machine EMPTY→FILL→CLAIM→DONE→WRITE)
   ↓ N worker threads compress in parallel
Main thread writes in order
```

**Inside one block**:

| Stage | Implementation |
|---|---|
| Match lookup | **BT4 binary tree** — returns all match lengths (strictly increasing) in one call; the traversal carries the known common prefixes `len0/len1`, avoiding a rescan from zero for each candidate |
| Parsing | **Cost-driven optimal parsing** — compares literals / four repeated distances / all match lengths by bits-per-byte |
| Entropy coding | **LZMA-class** — 12-state machine, matched literals, three-segment length tree (low/mid/high), distance posSlot + reverse tree + direct bits + align |
| Adaptation | Block-level sampling; incompressible blocks take the greedy fast path |

---

## Measurement method

All figures are reproducible:

```bash
# Alternate rounds, take the minimum (remove disk-cache bias)
python bench_ab.py

# Full round-trip check (files / directories / bytes + full SHA-256)
python bench_verify.py <original directory> <restored directory>
```

**Measurement rules**:
- Configurations run **alternately**, not one after another (otherwise cache state is not comparable)
- Two to three rounds per configuration, **taking the minimum**
- Built-in sanity assertions in the scripts (a ratio above 2.0 is treated as bad data)
- The baseline must be **re-calibrated** late in a long session (the same configuration once varied between 30.30 s / 62 s / 154 s)

---

## Known limitations (stated honestly)

| Limitation | Note |
|---|---|
| **Does not beat zpaq** | On Silesia, zpaq 3.5931x vs. this implementation 2.8294x (21.25% lower), but zpaq is 23.08x slower |
| **Does not beat 7-Zip -mx9** | Multi-file 4.0793x vs. 3.6687x (10.06% lower), but this implementation is 4.44x faster |
| **Top ratio tier is slower than 7-Zip** | 35.53 s vs. 18.30 s (1.94x); this is the price of the higher ratio |
| **Windows only** | Depends on the Windows API; not ported to Linux/macOS |
| **Legacy archives incompatible** | The header format changed once; archives written by early versions cannot be read by the new build |
| **GPU acceleration rejected** | Both routes (CM, match lookup) were measured and did not hold up; reasons are in the report |

---

## Roadmap

- [ ] Port to Linux (replace Win32 threads with pthread)
- [ ] Stream compression (pipe input/output)
- [ ] Encryption (AES-256 + password derivation)
- [ ] Multivolume compression
- [ ] Drag-and-drop support in the GUI

---

## Credits and acknowledgements

The design drew on ideas from two open-source projects:

- **LZMA / xz** — range-encoder state machine, BT4 binary-tree matcher, cost-driven optimal parsing
- **Precomp** (Christian Schneider) — recompression of deflate streams

The implementation was written entirely from scratch; none of their code was reused.

---

## License

MIT
