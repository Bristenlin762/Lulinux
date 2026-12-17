# Lulinux

A Unix-like operating system simulator in C for Linux. One host process runs a shell, user-space tasks, a weighted scheduler and a persistent inode filesystem. Every command runs inside the simulator. The shell cannot execute host programs.

[Watch the 56-second terminal demo on YouTube](https://youtu.be/1M9qRM6xPZo)

[![Three CPU-bound jobs in the simulator](docs/scheduler.png)](https://youtu.be/1M9qRM6xPZo)

The video replays captured terminal output with edited timing. It shows a pipeline, a disk remount, priority scheduling and job control.

## Run

Use Linux with glibc (including Ubuntu on WSL2), GCC, Make and Python 3 for tests. No root privileges or Python packages are required. Run these commands from the project root.

```sh
make
sh demo.sh
make test
make bench
./lulinux
```

The demo creates a temporary disk, writes 100,000 bytes through a pipeline, restarts the simulator, checks the file size and shows scheduling and process states. Interactive sessions use `lulu.img` by default. Supply a different image path with `./lulinux lab.img`. An exclusive host file lock prevents concurrent mounts. Use fresh or trusted, cleanly closed images only. Exit with `exit` or Ctrl-D.

## Try it in the simulator

```sh
mkdir notes
cd notes
echo "hello from lulinux" | upper > message
echo "second line" >> message
cat message
stat message
bytes < message
```

Start a new session for the following example. The first background job prints `[2]`. Job IDs are the first PID of each pipeline.

```sh
busy 0 &
sleep 100
ps
stop 2
jobs
renice 2 1
bg 2
kill 2
wait
```

Run `busy 0` in the foreground and press Ctrl-Z. Check `jobs`, run `fg JOB` with the printed number and press Ctrl-C. Ctrl-Z pauses an entire foreground pipeline. Ctrl-C terminates the simulated foreground group. Background jobs reading the terminal get EOF.

| Commands | Behavior |
| --- | --- |
| help, exit, pwd, cd, ls | Navigate the virtual directory tree |
| mkdir, rmdir, touch, rm, stat, df, sync | Create files and directories, inspect usage, flush the disk |
| echo, cat, upper, bytes, gen N | Print text, concatenate files, uppercase input, count bytes, generate N bytes |
| ps, jobs, wait [JOB] | Inspect tasks or wait for active children |
| sleep MS, busy MS | Block or compute for a wall-clock duration. busy 0 runs until killed |
| nice P CMD, renice JOB P | Set queue priority to -1, 0 or 1 |
| stop JOB, bg JOB, fg JOB, kill JOB | Control a pipeline by its group ID |
| zombie MS, orphan MS | Delay reaping a child or leave a sleeping child for PID 1 to adopt |

One command line supports single and double quotes, up to 16 stages, input redirection on the first stage, output or append on the last and a trailing ampersand. Shell control builtins run standalone. No expansion, escapes, scripts with control flow or host binaries.

## Design

- **src/kernel.c** keeps 64 task slots including PID 1. Each task owns a 128 KiB stack, a ucontext, a working directory reference and 16 descriptor slots. Stopping is independent of the wait reason. Exit closes handles, reparents children and leaves a zombie until the parent reaps it.
- The scheduler scans runnable tasks round-robin within each priority. A 19-turn cycle reserves 9, 6 and 4 turns for the three priority classes, skipping empty queues. The CPU stress workload unmasks SIGALRM and can be preempted without yielding. The host timer runs at 10 ms intervals. Other commands use explicit scheduling points or block. Timer interrupts stay masked during shared kernel and libc work. TICKS counts delivered preemptions, not exact CPU time. The signal handler uses Linux/glibc context switching, which lacks portable async-signal-safety guarantees.
- Pipelines use bounded 4 KiB circular buffers. Full writers and empty readers sleep until the other endpoint makes progress or closes. A reader sees EOF after draining a closed pipe. A writer fails when there are no readers.
- **src/fs.c** stores allocation bitmaps, 511 usable inodes and 8,191 usable 1 KiB blocks in a shared memory-mapped image. Directories contain fixed-size name/inode entries. Each inode has 12 direct addresses and one index block holding 256 more, for a 268 KiB maximum file size. Unlink drops a name immediately. Open handles keep the inode alive until their final close.
- **src/shell.c** parses the command line, creates pipelines and implements built-in workloads. The simulation uses a single shared host address space. There is no hardware boot, privilege isolation, MMU, journal or crash repair. The disk image uses native C layout. Keep a backup before experiments. Blocking host output or disk operations can stall the simulator.

## Validation

`make test` runs a C filesystem suite and 11 Python integration tests, including exhaustion, indirect addressing, unlink lifetime, remounting, preemption, job control, child adoption and pipe closure. The GitHub Actions workflow repeats the suite under UBSan. To run that build locally:

```sh
make clean
make test CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all"
make clean
```

`make bench` samples preemptions of three CPU-bound jobs for about two seconds, then times 50 write/read pairs at 8 and 128 KiB. Measurements include process startup, shell overhead, the host page cache and final sync. Compare repeated runs on the same machine. These are simulator measurements, not physical disk benchmarks.

## Known limitations

- Ctrl-C interrupts foreground jobs. The shell cannot currently interrupt the standalone wait builtin when it is waiting for a background job that never exits.
- Use distinct input and output files. Redirecting into the input can truncate it, and appending through a pipeline that reads the same file can grow it to the file size limit.
- Host exit status reports mount and final sync errors. Individual command failures do not propagate to the host shell.

## Background

Inspired by the process-management concepts in PennOS (University of Pennsylvania, CIS 548, Spring 2021). This independent implementation uses a custom inode image and its own command interface and tests. No course starter files or assignment documents are distributed. The initial implementation and tests were generated with OpenAI Codex.
