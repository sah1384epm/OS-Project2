# DESIGN

## Process tree
```
main  (opens no input file; owns temp output)
├── Stage 1  outlier detection   (reads file, validates, builds mask)
├── Stage 2  Min–Max             (whole row incl. outliers/tail)
└── Stage 3  windows + workers   (K = n/W; one worker per full window)
      └── worker j  (child of Stage 3 only, private pipe)
```
All 3 stages are siblings forked by `main`. `W`,`C` reach Stage 3 through inherited memory; the **file name** goes through pipe 1.

## Pipes and FD table (4 pipes created before the first fork)
| FD | main | Stage 1 | Stage 2 | Stage 3 | worker |
|---|---|---|---|---|---|
| P1 path (main→S1) | write | read | – | – | – |
| P2 array+mask (S1→S2) | – | write | read | – | – |
| P3 array+mask (S2→S3) | – | – | write | read | – |
| P4 rows (S3→main) | read | – | – | write | – |
| private pipe j | – | – | – | read (parent side) | write |

Closing order: after forking S1 main closes P1R,P2W; after S2 P2R,P3W; after S3 P3R,P4W, so main holds only P1W and P4R. Every child closes all inherited FDs except its two. The worker closes `from_stage2`, `to_main`, the read ends of its siblings and its own read end; Stage 3 closes the write end right after each fork. The temp output file is opened **after** the 3 forks so no child inherits it. After the path is sent, P1W is closed (so Stage 1 can also see EOF); P4R is closed before `waitpid` so a failed run can never block a stage in `write` (it gets EPIPE; `SIGPIPE` is ignored).

## Protocol (binary, length-prefixed)
Header 16 B: `magic u32 | type u32 | payload_len u64`; payload = fixed-width host-endian fields (same machine/binary; no versioning). Types: PATH(len,bytes), ARRAY(seq,n,n×double,n×mask byte), WORKER_RESULT(window,count,values), ROW_RESULT(seq,K,W,K×[chunk_id,W values]), DONE(total rows), ERROR(code,text). Why binary: no precision loss for doubles, no parsing cost for 100k samples, trivially bounded sizes. `write_all/read_all` loop over partial I/O and `EINTR`; EOF before a header = `Eof`, EOF inside a message = error; bad magic/type, length > 16 MiB, wrong ARRAY/ROW size, mask ∉ {0,1}, wrong sequence/chunk/window id are rejected. No pointers or `std::` objects are sent.

A stream is valid only if it ends with DONE whose count equals the rows seen. Plain EOF is never success. Each stage forwards ERROR downstream (and prints it once at its origin), then exits 1. `main` succeeds only if: DONE received with matching row count, all ROW_RESULTs valid, all 3 stages `waitpid` → exit 0, file flushed/fsynced/closed, `rename` OK.

## Worker scheduling (C)
Batch strategy: fork ≤ C workers (so ≤ C unreaped at any moment), read each private pipe **in window order until the full message arrives**, then `waitpid` the whole batch. Draining before `waitpid` prevents the deadlock where a worker is blocked writing >64 KiB to a full pipe while the parent waits for it. Workers finish in any order; results are placed by window id, so output order is the input order. K = 0 → no fork, but a `ROW seq 0` result is still sent. Replacement uses the initial normalized array + mask only (left/right nearest healthy index precomputed in O(W), search never leaves the window).

## Errors and output safety
Invalid args/path/token/range/length, fork/pipe/read/write/waitpid failures, EPIPE, truncated messages, worker crash or short answer, non-zero stage exit → run fails: temp file unlinked, previous `output.txt` kept, all children reaped (failed batch: close read ends, `waitpid` all), no zombies. Data errors carry the physical line number (blank lines counted, not sequenced). The temp file is created in the working directory so `rename` is atomic.
