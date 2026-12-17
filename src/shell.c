#include "kernel.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int number(const char *s, int min, int max) {
  if (!s || !*s)
    return INT_MIN;
  char *end;
  long n = strtol(s, &end, 10);
  return *end || n < min || n > max ? INT_MIN : (int)n;
}
static int error(const char *s) {
  dprintf(2, "lulinux: %s\n", s);
  return 1;
}
static void show_tasks(int jobs) {
  const char *states[] = {"empty", "ready", "running", "sleep",
                          "read",  "write", "wait",    "zombie"};
  print("PID PPID JOB PRI STATE TURNS TICKS CMD\n");
  for (int i = jobs; i < MAXPROC; i++) {
    Task *t = &tasks[i];
    if (!t->state)
      continue;
    print("%d %d %d %d %s %llu %llu %s\n", t->pid, t->ppid, t->group,
          t->priority, t->stopped ? "stopped" : states[t->state],
          (unsigned long long)t->dispatches, (unsigned long long)t->ticks,
          i ? t->argv[0] : "shell");
  }
}
static void pwd(int id) {
  if (id == ROOT)
    return;
  int p = parent_of(id);
  pwd(p);
  char name[NAME_LEN];
  for (int i = 0;; i++) {
    int n = entry(p, i, name);
    if (n < 0)
      return;
    if (n == id) {
      print("/%s", name);
      return;
    }
  }
}
static int copy(int fd, int count) {
  if (current->fd[fd].inode && current->fd[fd].inode == current->fd[1].inode)
    return error("input and output are the same file");
  char buf[1024];
  size_t total = 0;
  for (;;) {
    ssize_t n = read_fd(fd, buf, sizeof buf);
    if (n < 0)
      return error("read failed");
    if (!n)
      break;
    if (!count && output(buf, n))
      return 1;
    total += n;
    checkpoint();
  }
  if (count)
    print("%zu\n", total);
  return 0;
}
#define IS(x) (!strcmp(a[0], x))
int command(char **a) {
  int cwd = current->cwd;
  char *path = a[1];
  if (IS("help")) {
    print("echo cat upper bytes gen pwd cd ls mkdir rmdir touch rm stat df "
          "sync\nps jobs sleep busy zombie orphan nice renice kill stop bg fg "
          "wait exit\n");
    return 0;
  }
  if (IS("echo")) {
    for (int i = 1; a[i]; i++)
      print("%s%s", i > 1 ? " " : "", a[i]);
    print("\n");
    return 0;
  }
  if (IS("pwd")) {
    if (cwd == ROOT)
      print("/");
    else
      pwd(cwd);
    print("\n");
    return 0;
  }
  if (IS("ps")) {
    show_tasks(0);
    return 0;
  }
  if (IS("df")) {
    print("%d free data blocks of 8191\n", free_blocks());
    return 0;
  }
  if (IS("sync"))
    return sync_disk() != 0;
  if (IS("sleep") || IS("busy") || IS("gen")) {
    int n = number(path, 0, 100000000);
    if (n < 0)
      return error("expected nonnegative integer");
    if (IS("busy"))
      spin(n);
    else if (IS("sleep"))
      pause_ms(n);
    else {
      char buf[1024];
      memset(buf, 'x', sizeof buf);
      while (n) {
        int k = n > 1024 ? 1024 : n;
        if (output(buf, k))
          return 1;
        n -= k;
        checkpoint();
      }
    }
    return 0;
  }
  if (IS("zombie") || IS("orphan")) {
    int n = number(path, 1, 100000000);
    if (n < 1)
      return error("expected lifetime in ms");
    char *args[] = {"sleep", IS("zombie") ? "0" : path, NULL};
    int child =
        spawn(args, current->group, current->priority, (Fd){0}, (Fd){0});
    if (child < 0)
      return error("process table full");
    if (IS("zombie")) {
      pause_ms(n);
      wait_group(current->group, 1);
    }
    return 0;
  }
  if (IS("upper")) {
    if (current->fd[0].inode && current->fd[0].inode == current->fd[1].inode)
      return error("input and output are the same file");
    char buf[1024];
    ssize_t n;
    while ((n = input(buf, sizeof buf)) > 0) {
      for (int i = 0; i < n; i++)
        buf[i] = toupper((unsigned char)buf[i]);
      if (output(buf, n))
        return 1;
      checkpoint();
    }
    return n < 0;
  }
  int id = path ? lookup(cwd, path) : cwd;
  if (IS("cat") || IS("bytes")) {
    if (!path)
      return copy(0, IS("bytes"));
    for (int i = 1; a[i]; i++) {
      int fd = open_read(a[i]);
      if (fd < 0)
        return error("expected a file");
      int rc = copy(fd, IS("bytes"));
      close_fd(current->fd + fd, 0);
      if (rc)
        return rc;
    }
    return 0;
  }
  if (IS("ls")) {
    if (!is_dir(id))
      return error("expected directory");
    char name[NAME_LEN];
    for (int i = 0;; i++) {
      int v = entry(id, i, name);
      if (v < 0)
        break;
      if (v)
        print("%s%s\n", name, is_dir(v) ? "/" : "");
    }
    return 0;
  }
  if (!path)
    return error("unknown command or missing argument");
  if (IS("mkdir"))
    return create_node(cwd, path, 1) > 0 ? 0 : error("mkdir failed");
  if (IS("touch"))
    return (id > 0 ? !is_dir(id) : create_node(cwd, path, 0) > 0)
               ? 0
               : error("touch failed");
  if (IS("rm") || IS("rmdir"))
    return unlink_node(cwd, path, IS("rmdir")) ? error("cannot remove") : 0;
  if (IS("stat") && id > 0) {
    print("inode=%d type=%s size=%zu\n", id, is_dir(id) ? "dir" : "file",
          length(id));
    return 0;
  }
  return error("unknown command or missing file");
}
typedef struct {
  char *args[ARGS + 1], *in, *out;
  int append, argc;
} Stage;
enum { STAGES = 16, LINE = 1024 };
// Operators are recognized outside quotes, including adjacent redirections.
static int parse(char *line, char *buf, Stage *cmd, int *bg) {
  int i = 0, redir = 0;
  char *s = line;
  while (*s) {
    if (isspace((unsigned char)*s)) {
      s++;
      continue;
    }
    Stage *c = cmd + i;
    if (strchr("|<>&", *s)) {
      if (redir)
        return -1;
      char op = *s++;
      if (op == '&') {
        while (isspace((unsigned char)*s))
          s++;
        if (*s)
          return -1;
        *bg = 1;
        break;
      }
      if (op == '|') {
        if (!c->argc || c->out || ++i >= STAGES)
          return -1;
        continue;
      }
      if (op == '<') {
        if (i || c->in)
          return -1;
        redir = 1;
      } else {
        if (c->out)
          return -1;
        redir = 2;
        if (*s == '>') {
          s++;
          c->append = 1;
        }
      }
      continue;
    }
    char *word = buf;
    while (*s && !isspace((unsigned char)*s) && !strchr("|<>&", *s)) {
      if (*s == '\'' || *s == '"') {
        char quote = *s++;
        while (*s && *s != quote)
          *buf++ = *s++;
        if (!*s)
          return -1;
        s++;
      } else
        *buf++ = *s++;
    }
    *buf++ = 0;
    if (redir == 1)
      c->in = word;
    else if (redir == 2)
      c->out = word;
    else {
      if (c->argc >= ARGS)
        return -1;
      c->args[c->argc++] = word;
    }
    redir = 0;
  }
  if (redir || !cmd[i].argc)
    return i || *bg || cmd[i].in || cmd[i].out ? -1 : 0;
  return i + 1;
}
static int builtin(char **a) {
  if (IS("exit"))
    return 2;
  if (IS("cd")) {
    int id = lookup(current->cwd, a[1] ? a[1] : "/");
    if (!is_dir(id))
      return error("cd failed");
    retain(id);
    release(current->cwd);
    current->cwd = id;
    return 1;
  }
  if (IS("jobs")) {
    show_tasks(1);
    return 1;
  }
  if (IS("wait") && !a[1]) {
    wait_group(0, 1);
    return 1;
  }
  if (IS("fg") || IS("bg") || IS("kill") || IS("stop") || IS("wait") ||
      IS("renice")) {
    int g = number(a[1], 2, INT_MAX), found = 0;
    for (int i = 1; i < MAXPROC; i++) {
      Task *t = tasks + i;
      if (!t->state || t->group != g)
        continue;
      found = 1;
      if (IS("renice")) {
        int n = number(a[2], -1, 1);
        if (n < -1)
          return error("expected priority -1, 0 or 1");
        t->priority = n;
      }
    }
    if (!found)
      return error("no such job");
    if (!IS("renice") && !IS("wait"))
      control(g, IS("kill") ? 0 : IS("stop") ? -1 : 1);
    if (IS("fg") || IS("wait")) {
      if (IS("fg"))
        foreground = g;
      wait_group(g, 1);
      foreground = 0;
    }
    return 1;
  }
  return 0;
}
static int run(char *line) {
  Stage c[STAGES] = {0};
  char buf[LINE * 2 + 2];
  int bg = 0;
  int n = parse(line, buf, c, &bg);
  if (n < 0) {
    error("syntax error");
    return 0;
  }
  if (!n)
    return 0;
  if (n == 1 && !bg && !c->in && !c->out) {
    int b = builtin(c->args);
    if (b)
      return b == 2;
  }
  int priority = 0;
  char **first = c[0].args;
  if (!strcmp(first[0], "nice")) {
    priority = number(first[1], -1, 1);
    if (priority < -1 || !first[2]) {
      error("nice PRIORITY COMMAND");
      return 0;
    }
    first += 2;
  }
  int slots = 0;
  for (int i = 1; i < MAXPROC; i++)
    slots += tasks[i].state == EMPTY;
  if (slots < n) {
    error("process table full");
    return 0;
  }
  int cwd = current->cwd, g = 0;
  Fd in = {0}, out = {0};
  if (c->in) {
    int id = lookup(cwd, c->in);
    if (id < 1 || is_dir(id)) {
      error("cannot open input");
      return 0;
    }
    retain(id);
    in.inode = id;
  }
  Stage *end = &c[n - 1];
  if (end->out) {
    int id = lookup(cwd, end->out);
    if (id < 1)
      id = create_node(cwd, end->out, 0);
    if (id < 1 || is_dir(id)) {
      close_fd(&in, 0);
      error("cannot open output");
      return 0;
    }
    if (!end->append)
      truncate_file(id);
    retain(id);
    out = (Fd){.inode = id, .append = end->append};
  }
  for (int i = 0; i < n; i++) {
    Pipe *p = NULL;
    if (i < n - 1) {
      p = calloc(1, sizeof *p);
      if (!p)
        abort();
      p->readers = p->writers = 1;
    }
    int pid = spawn(i ? c[i].args : first, g, priority, in,
                    p ? (Fd){.pipe = p} : out);
    if (!g)
      g = pid;
    in = (Fd){.pipe = p};
  }
  if (bg)
    print("[%d]\n", g);
  else {
    foreground = g;
    wait_group(g, 1);
    foreground = 0;
  }
  return 0;
}
static void shell(void) {
  for (;;) {
    wait_group(0, 0);
    if (interactive)
      print("lulinux$ ");
    char line[LINE], ch;
    int n = 0, longline = 0;
    ssize_t r;
    while ((r = input(&ch, 1)) > 0 && ch != '\n') {
      if (n < LINE - 1)
        line[n++] = ch;
      else
        longline = 1;
    }
    if (!n && r <= 0)
      return;
    line[n] = 0;
    if (longline)
      error("line too long");
    else if (run(line))
      return;
    checkpoint();
  }
}
int main(int argc, char **argv) {
  if (argc > 2 || mount_disk(argc == 2 ? argv[1] : "lulu.img"))
    return error("cannot mount disk (locked or invalid image)");
  // Pass the function address so the scheduler can run the shell as PID 1.
  // Calling shell() here would bypass task and scheduler initialization.
  boot(shell);
  // The host exit code currently reports only image writeback failure.
  return sync_disk() != 0;
}
