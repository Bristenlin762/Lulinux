#pragma once
#include "fs.h"
#include <stdint.h>
#include <ucontext.h>
enum { FD_MAX = 16, MAXPROC = 64, ARGS = 32, STACK = 128 * 1024, CAP = 4096 };
typedef enum { EMPTY, READY, RUN, SLEEP, READING, WRITING, WAIT, ZOMBIE } State;
typedef struct {
  char data[CAP];
  int head, len, readers, writers;
} Pipe;
typedef struct {
  int inode, append;
  size_t offset;
  Pipe *pipe;
} Fd;
// Task is the simulated process control block (PCB). Each live task has
// its own saved execution state but shares the host process address space.
typedef struct {
  int pid, ppid, group, priority, stopped, cwd, status, waitgroup;
  State state;
  uint64_t wake, dispatches, ticks;
  Fd fd[FD_MAX];
  char *argv[ARGS + 1];
  // Includes saved registers (such as PC and SP) and the signal mask.
  // stack below holds the actual call frames while this task is paused.
  ucontext_t ctx;
  _Alignas(16) char stack[STACK];
} Task;
extern Task tasks[MAXPROC], *current;
extern int foreground, interactive;
uint64_t now_ms(void);
void boot(void (*shell)(void));
int spawn(char **argv, int group, int priority, Fd input, Fd output);
void close_fd(Fd *fd, int out);
void pause_ms(int ms);
void spin(int ms);
void control(int group, int action);
int wait_group(int group, int block);
int command(char **args);
int open_read(const char *path);
ssize_t read_fd(int index, void *buf, size_t n);
ssize_t input(void *buf, size_t n);
int output(const void *buf, size_t n);
void print(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void checkpoint(void);
