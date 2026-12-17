#include "kernel.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

Task tasks[MAXPROC], *current;
int foreground, interactive;
static ucontext_t scheduler;
static sigset_t timer;
static volatile sig_atomic_t interrupt, stop, expired;
static int nextpid = 2;
static void (*shell_main)(void);
uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void yield(State state) {
  current->state = state;
  swapcontext(&current->ctx, &scheduler);
}
// Only pure CPU workloads unmask SIGALRM. No interrupted allocator or stdio
// calls.
static void tick(int sig) {
  (void)sig;
  int saved = errno;
  expired = 1;
  swapcontext(&current->ctx, &scheduler);
  errno = saved;
}
static void terminal(int sig) {
  if (sig == SIGINT)
    interrupt = 1;
  else
    stop = 1;
}
void spin(int ms) {
  uint64_t start = now_ms();
  sigprocmask(SIG_UNBLOCK, &timer, NULL);
  while (!ms || now_ms() - start < (unsigned)ms)
    __asm__ volatile("" ::: "memory");
  sigprocmask(SIG_BLOCK, &timer, NULL);
}
void checkpoint(void) { yield(READY); }
void pause_ms(int ms) {
  current->wake = now_ms() + ms;
  yield(SLEEP);
}
void close_fd(Fd *fd, int out) {
  if (fd->inode)
    release(fd->inode);
  Pipe *p = fd->pipe;
  if (p) {
    if (out)
      p->writers--;
    else
      p->readers--;
    if (!p->readers && !p->writers)
      free(p);
  }
  *fd = (Fd){0};
}
static void finish(Task *t, int status) {
  t->status = status;
  t->state = ZOMBIE;
  t->stopped = 0;
  for (int i = 0; i < FD_MAX; i++)
    close_fd(&t->fd[i], i);
  release(t->cwd);
  for (int i = 0; i < MAXPROC; i++)
    if (tasks[i].ppid == t->pid)
      tasks[i].ppid = 1;
}
static void start(void) {
  if (current->pid == 1) {
    shell_main();
    finish(current, 0);
  } else {
    int rc = command(current->argv);
    finish(current, rc);
  }
}
static void init_context(Task *t) {
  getcontext(&t->ctx);
  t->ctx.uc_link = &scheduler;
  t->ctx.uc_stack.ss_sp = t->stack;
  t->ctx.uc_stack.ss_size = STACK;
  // Prepare a first entry at start() without running it or creating a
  // host thread. Returning from start() resumes uc_link (the scheduler).
  makecontext(&t->ctx, start, 0);
}
int spawn(char **argv, int group, int priority, Fd in, Fd out) {
  for (int i = 1; i < MAXPROC; i++) {
    Task *t = tasks + i;
    if (t->state != EMPTY)
      continue;
    memset(t, 0, offsetof(Task, stack));
    t->pid = nextpid++;
    t->ppid = current->pid;
    t->group = group ? group : t->pid;
    t->state = READY;
    t->priority = priority;
    t->cwd = current->cwd;
    retain(t->cwd);
    t->fd[0] = in;
    t->fd[1] = out;
    for (int j = 0; argv[j]; j++)
      if (!(t->argv[j] = strdup(argv[j])))
        abort();
    init_context(t);
    return t->pid;
  }
  return -1;
}
void control(int group, int action) {
  for (int i = 1; i < MAXPROC; i++) {
    Task *t = &tasks[i];
    if (t->state == EMPTY || t->state == ZOMBIE || t->group != group)
      continue;
    if (!action)
      finish(t, 143);
    else
      t->stopped = action < 0;
  }
}
static int matches(Task *t, int parent, int group) {
  return t->state != EMPTY && t->ppid == parent &&
         (!group || t->group == group);
}
// Return the last stage's status. Stopped children remain waitable.
int wait_group(int group, int block) {
  int result = 0, last = 0;
  for (;;) {
    int active = 0;
    for (int i = 1; i < MAXPROC; i++) {
      Task *t = tasks + i;
      if (!matches(t, current->pid, group))
        continue;
      if (t->state == ZOMBIE) {
        if (t->pid > last) {
          last = t->pid;
          result = t->status;
        }
        for (int j = 0; t->argv[j]; j++)
          free(t->argv[j]);
        t->state = EMPTY;
      } else if (!t->stopped)
        active++;
    }
    if (!active || !block)
      return result;
    current->waitgroup = group;
    yield(WAIT);
  }
}
static int readable(Task *t) {
  Pipe *p = t->fd[0].pipe;
  if (p)
    return p->len || !p->writers;
  struct pollfd f = {.fd = 0, .events = POLLIN};
  return poll(&f, 1, 0) > 0;
}
ssize_t input(void *buf, size_t n) { return read_fd(0, buf, n); }
int open_read(const char *path) {
  int id = lookup(current->cwd, path);
  if (id < 1 || is_dir(id))
    return -1;
  for (int i = 2; i < FD_MAX; i++) {
    Fd *fd = current->fd + i;
    if (fd->inode || fd->pipe)
      continue;
    retain(id);
    fd->inode = id;
    return i;
  }
  return -1;
}
ssize_t read_fd(int index, void *buf, size_t n) {
  if (index < 0 || index >= FD_MAX || index == 1)
    return -1;
  Fd *fd = current->fd + index;
  if (index > 0 && !fd->inode)
    return -1;
  if (fd->inode) {
    ssize_t k = transfer(fd->inode, fd->offset, buf, n, 0);
    if (k > 0)
      fd->offset += k;
    return k;
  }
  if (!fd->pipe && current->pid != 1 && current->group != foreground)
    return 0;
  while (!readable(current)) {
    yield(READING);
    if (!fd->pipe && current->pid != 1 && current->group != foreground)
      return 0;
  }
  Pipe *p = fd->pipe;
  if (!p)
    return read(0, buf, n);
  if (n > (size_t)p->len)
    n = p->len;
  for (size_t i = 0; i < n; i++)
    ((char *)buf)[i] = p->data[(p->head + i) % CAP];
  p->head = (p->head + n) % CAP;
  p->len -= n;
  return n;
}
int output(const void *buf, size_t n) {
  Fd *fd = &current->fd[1];
  const char *s = buf;
  while (n) {
    ssize_t k;
    if (fd->pipe) {
      Pipe *p = fd->pipe;
      while (p->len == CAP && p->readers)
        yield(WRITING);
      if (!p->readers)
        return -1;
      k = CAP - p->len;
      if ((size_t)k > n)
        k = n;
      for (int i = 0; i < k; i++)
        p->data[(p->head + p->len + i) % CAP] = s[i];
      p->len += k;
    } else if (fd->inode) {
      if (fd->append)
        fd->offset = length(fd->inode);
      k = transfer(fd->inode, fd->offset, (void *)s, n, 1);
      if (k > 0)
        fd->offset += k;
      else
        dprintf(2, "write: file or disk full\n");
    } else {
      k = write(1, s, n);
      if (k < 0 && errno == EINTR)
        continue;
    }
    if (k <= 0)
      return -1;
    n -= k;
    s += k;
  }
  return 0;
}
void print(const char *fmt, ...) {
  char s[2048];
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(s, sizeof s, fmt, args);
  va_end(args);
  if (n > 0)
    output(s, n < (int)sizeof s ? n : (int)sizeof s - 1);
}
static int wakeable(Task *t) {
  switch (t->state) {
  case SLEEP:
    return now_ms() >= t->wake;
  case READING:
    return readable(t);
  case WRITING:
    return !t->fd[1].pipe->readers || t->fd[1].pipe->len < CAP;
  case WAIT:
    for (int i = 1; i < MAXPROC; i++) {
      Task *c = tasks + i;
      if (matches(c, t->pid, t->waitgroup) && c->state != ZOMBIE && !c->stopped)
        return 0;
    }
    return 1;
  default:
    return 0;
  }
}
// A 19-slot cycle gives high, normal and low queues 9:6:4 turns.
static Task *pick(void) {
  static const int order[] = {0, 1, 2, 0, 1, 0, 2, 0, 1, 0,
                              1, 2, 0, 1, 0, 2, 0, 1, 0};
  static unsigned cursor, last[3];
  for (int j = 0; j < 19; j++) {
    int q = order[cursor++ % 19];
    for (int k = 0; k < MAXPROC; k++) {
      Task *t = &tasks[++last[q] % MAXPROC];
      if (t->state == READY && !t->stopped && t->priority == q - 1)
        return t;
    }
  }
  return NULL;
}
void boot(void (*shell)(void)) {
  // Store the callback. PID 1 calls it from start() on its first dispatch.
  shell_main = shell;
  interactive = isatty(0);
  sigemptyset(&timer);
  sigaddset(&timer, SIGALRM);
  sigprocmask(SIG_BLOCK, &timer, NULL);
  struct sigaction sa = {.sa_handler = tick, .sa_flags = SA_RESTART};
  sigemptyset(&sa.sa_mask);
  sigaction(SIGALRM, &sa, NULL);
  sa.sa_handler = terminal;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTSTP, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);
  Task *root = &tasks[0];
  root->pid = root->group = 1;
  root->state = READY;
  root->priority = -1;
  root->cwd = ROOT;
  retain(ROOT);
  init_context(root);
  struct itimerval it = {.it_interval = {0, 10000}, .it_value = {0, 10000}};
  setitimer(ITIMER_REAL, &it, NULL);
  while (root->state != ZOMBIE) {
    if (interrupt || stop) {
      if (foreground)
        control(foreground, interrupt ? 0 : -1);
      interrupt = stop = 0;
    }
    for (int i = 0; i < MAXPROC; i++)
      if (!tasks[i].stopped && wakeable(&tasks[i]))
        tasks[i].state = READY;
    current = pick();
    if (!current) {
      struct pollfd f = {0, POLLIN, 0};
      int tty = 0;
      for (int i = 0; i < MAXPROC; i++)
        if (tasks[i].state == READING && !tasks[i].stopped &&
            !tasks[i].fd[0].pipe)
          tty = 1;
      poll(&f, tty, 5);
      continue;
    }
    current->dispatches++;
    current->state = RUN;
    expired = 0;
    // Save the scheduler context, then enter or resume one task on this
    // same host thread. Control returns here on yield, preemption or exit.
    swapcontext(&scheduler, &current->ctx);
    if (expired) {
      current->ticks++;
      current->state = READY;
    }
  }
  for (int i = 1; i < MAXPROC; i++)
    if (tasks[i].state != EMPTY)
      control(tasks[i].group, 0);
  current = root;
  wait_group(0, 0);
}
