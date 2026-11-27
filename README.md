# OS Project 2 — «یک ثانیه از صدای شهر»

Multi-process pipeline (fork + pipe only): `main → Stage 1 (outliers) → Stage 2 (Min–Max) → Stage 3 (windows + workers) → main → output.txt`.

## Build / run / test
```
make                                 # builds ./os_project2 (g++ -std=c++17)
./os_project2 input.txt              # W = 44100, C = 4
./os_project2 input.txt 10000 2      # W = 10000, C = 2
./os_project2 input.txt 8            # only W given, C stays 4
make test                            # unit tests + 8 end-to-end groups (+ experiments smoke run)
make run-experiments                 # prints the output of the 3 experiments
```
Result is written to `output.txt` in the current directory (via a temp file + `rename`). Errors/debug go to `stderr`.

## Arguments
| arg | meaning | range | default |
|---|---|---|---|
| 1 (required) | input path | non-empty | – |
| 2 | window size W | integer 2..44100 | 44100 |
| 3 | max live workers C | integer 1..4 | 4 |

W and C must be plain positive decimal digit strings (no sign, spaces, decimals). 1–3 arguments only; anything else → exit 2.

## Limits / decisions
- Row length 1..100000 samples; token regex and |x| ≤ 1e100 as specified; overflow/underflow (`ERANGE`) fails the run.
- Separators: space, tab (also `\r \v \f` are treated as whitespace so CRLF files work).
- Linux only; no threads/sockets/FIFO/shared memory/`system()`.
- Exit code: 0 success, 1 runtime failure, 2 usage error. On failure `output.txt` (old) is untouched and the temp file is removed.
- Tests use an `LD_PRELOAD` shim (`tests/forkshim.c`) only to log `fork/waitpid` and inject faults; the program itself has no test hooks.
