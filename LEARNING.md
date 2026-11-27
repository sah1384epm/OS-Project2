# LEARNING

## Experiment 1 — memory after fork (`experiments/exp1_fork_memory.cpp`)
**Prediction:** the child changes `x` from 10 to 99; the parent still sees 10, because `fork` gives the child a copy-on-write copy of the address space.
**Observation:** child prints `x=99`, parent prints `x=10`; both print the *same virtual address* of `x`.
**Explanation:** same virtual address, different physical page after the first write (COW). Therefore workers must send results back through a pipe; writing into inherited memory is invisible to Stage 3.

## Experiment 2 — lost EOF (`experiments/exp2_lost_eof.cpp`)
**Prediction:** the reader gets the data but never EOF while the parent keeps an extra write end open.
**Observation:** the child received 5 bytes, then reported ~4×0.7 s "no data, no EOF" while the parent slept; EOF arrived immediately after the parent called `close(fd[1])`.
**Explanation:** EOF is delivered only when *all* write-end descriptors of the pipe (in every process) are closed. This is why every stage and worker closes all unrelated FDs, and why the temp output is opened after the forks.

## Experiment 3 — big response and `waitpid` order (`experiments/exp3_big_pipe.cpp`)
**Prediction:** a child writing 512 KiB blocks after ~64 KiB (pipe full); `waitpid` before reading would wait forever; draining first avoids it.
**Observation:** A (waitpid first, 1 s polling timeout): child still running, stuck in `write`; after draining 524288 bytes it exited 0. B (drain, then `waitpid`): finished immediately.
**Explanation:** classic deadlock — parent waits for the child, child waits for the parent to read. Stage 3 therefore reads every worker's full answer before `waitpid`.

## Use of AI
I used Claude (Anthropic) to help understand the assignment, design the protocol/FD plan, write the C++ code, the test suite and the documentation.
I did not accept the output blindly: I read every file, compiled with `-Wall -Wextra -Wpedantic`, and explained each design decision to myself (fork/FD inheritance, EOF, partial I/O, deadlock).
Correctness was checked with unit tests, an independent Python reference implementation compared end-to-end, boundary inputs (lengths 1/49/50/51/100, W−1/W/W+1/2W), and an `LD_PRELOAD` shim that counts `fork`/`waitpid` and injects stage/worker crashes.
I also did a mutation check (changing the percentile formula) to confirm the tests fail when the code is wrong.
The three experiments were run and their output compared with my predictions before writing this file.

