#include "fs.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
  char path[] = "/tmp/lulinux-XXXXXX";
  int fd = mkstemp(path);
  assert(fd >= 0);
  close(fd);
  assert(mount_disk(path) == 0);
  unlink(path);
  int dir = create_node(ROOT, "work", 1);
  assert(dir > 1 && lookup(dir, "../work/./") == dir);
  assert(create_node(dir, ".", 0) < 0);
  int id = create_node(dir, "data", 0);
  assert(id > 0 && lookup(ROOT, "/work/data") == id);
  assert(unlink_node(ROOT, "work", 1) < 0);
  int initial = free_blocks();
  char buf[BLOCK], check[BLOCK];
  for (int i = 0; i < 268; i++) {
    memset(buf, i, sizeof buf);
    assert(transfer(id, i * BLOCK, buf, BLOCK, 1) == BLOCK);
  }
  assert(transfer(id, length(id), buf, 1, 1) < 0);
  assert(initial - free_blocks() == 269);
  for (int i = 267; i >= 0; i--) {
    assert(transfer(id, i * BLOCK, check, BLOCK, 0) == BLOCK);
    memset(buf, i, sizeof buf);
    assert(!memcmp(buf, check, BLOCK));
  }
  retain(id);
  assert(!unlink_node(dir, "data", 0));
  assert(lookup(dir, "data") < 0 && length(id) == 268 * BLOCK);
  release(id);
  assert(initial == free_blocks());
  // Fill the disk, including index blocks, then check complete reclamation.
  char name[30];
  int count = 0;
  while (free_blocks()) {
    snprintf(name, sizeof name, "file%d", count++);
    int f = create_node(dir, name, 0);
    assert(f > 0);
    for (int i = 0; i < 268; i++)
      if (transfer(f, length(f), buf, BLOCK, 1) < 0)
        break;
    assert(count < 40);
  }
  while (count) {
    snprintf(name, sizeof name, "file%d", --count);
    assert(!unlink_node(dir, name, 0));
  }
  assert(!unlink_node(ROOT, "work", 1));
  assert(free_blocks() == 8190);
  for (int i = 0; i < 510; i++) {
    snprintf(name, sizeof name, "file%d", i);
    assert(create_node(ROOT, name, 0) > 0);
  }
  assert(create_node(ROOT, "overflow", 0) < 0);
  puts(
      "PASS filesystem boundaries, unlink lifetime, disk and inode exhaustion");
}
