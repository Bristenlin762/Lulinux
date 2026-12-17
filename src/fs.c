#include "fs.h"
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
  COUNT = 512,
  BLOCKS = 8192,
  MAGIC = 0x4c554c31,
  INDIRECT = BLOCK / sizeof(uint32_t)
};
typedef struct {
  uint32_t size, parent, dir, links, direct[DIRECT], indirect;
} Inode;
typedef struct {
  uint32_t id;
  char name[NAME_LEN];
} Entry;
typedef union {
  uint32_t addr[INDIRECT];
  unsigned char data[BLOCK];
} Block;
// One host file holds the whole simulated disk. Directory entries, inodes
// and file contents live inside this image. The .img suffix is optional.
typedef struct {
  uint32_t magic;
  unsigned char used[COUNT / 8], busy[BLOCKS / 8];
  Inode nodes[COUNT];
  Block blocks[BLOCKS];
} Disk;
static Disk *d;
static unsigned refs[COUNT];
static int bit(unsigned char *map, int i) {
  return map[i / 8] & (1u << (i % 8));
}
static void clear(unsigned char *map, int i) { map[i / 8] &= ~(1u << (i % 8)); }
static int alloc_bit(unsigned char *map, int max) {
  for (int i = 1; i < max; i++)
    if (!bit(map, i)) {
      map[i / 8] |= 1u << (i % 8);
      return i;
    }
  return 0;
}
int free_blocks(void) {
  int n = 0;
  for (int i = 1; i < BLOCKS; i++)
    n += !bit(d->busy, i);
  return n;
}
int mount_disk(const char *path) {
  int fd = open(path, O_RDWR | O_CREAT, 0600);
  struct stat s;
  if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) || fstat(fd, &s) ||
      !S_ISREG(s.st_mode))
    return -1;
  if (s.st_size == 0) {
    if (ftruncate(fd, sizeof(Disk)))
      return -1;
  } else if (s.st_size != sizeof(Disk))
    return -1;
  // MAP_SHARED makes writes through d update the file-backed pages.
  // Keep fd open for the session so the exclusive mount lock stays held.
  d = mmap(NULL, sizeof(Disk), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (d == MAP_FAILED)
    return -1;
  if (!s.st_size) {
    alloc_bit(d->used, COUNT);
    d->nodes[ROOT] = (Inode){.dir = 1, .parent = ROOT, .links = 1};
    d->magic = MAGIC;
  }
  return d->magic == MAGIC && d->nodes[ROOT].dir ? 0 : -1;
}
// Wait for dirty pages in this mapping to be written back to the image.
// Linux may also flush them earlier. This does not make updates atomic.
int sync_disk(void) { return msync(d, sizeof(Disk), MS_SYNC); }
int is_dir(int id) { return id > 0 && d->nodes[id].dir; }
int parent_of(int id) { return d->nodes[id].parent; }
size_t length(int id) { return d->nodes[id].size; }
static int new_block(void) {
  int b = alloc_bit(d->busy, BLOCKS);
  if (b)
    memset(&d->blocks[b], 0, BLOCK);
  return b;
}
// Allocate an indirect index only if its first data block can also be reserved.
static int map_block(Inode *node, unsigned i, int create) {
  if (i >= DIRECT + INDIRECT)
    return 0;
  uint32_t *p;
  int fresh = 0;
  if (i < DIRECT)
    p = &node->direct[i];
  else {
    if (!node->indirect && create) {
      node->indirect = new_block();
      fresh = 1;
    }
    if (!node->indirect)
      return 0;
    p = &d->blocks[node->indirect].addr[i - DIRECT];
  }
  if (!*p && create)
    *p = new_block();
  if (!*p && fresh) {
    clear(d->busy, node->indirect);
    node->indirect = 0;
  }
  return *p;
}
ssize_t transfer(int id, size_t pos, void *buf, size_t n, int wr) {
  Inode *node = &d->nodes[id];
  if (pos > node->size)
    return -1;
  if (!wr && n > node->size - pos)
    n = node->size - pos;
  size_t done = 0;
  while (done < n) {
    int b = map_block(node, pos / BLOCK, wr);
    if (!b)
      return done ? (ssize_t)done : -1;
    size_t k = BLOCK - pos % BLOCK;
    if (k > n - done)
      k = n - done;
    unsigned char *a = d->blocks[b].data + pos % BLOCK,
                  *z = (unsigned char *)buf + done;
    if (wr)
      memcpy(a, z, k);
    else
      memcpy(z, a, k);
    pos += k;
    done += k;
    if (wr && pos > node->size)
      node->size = pos;
  }
  return done;
}
void truncate_file(int id) {
  Inode *node = &d->nodes[id];
  for (unsigned i = 0; i * BLOCK < node->size; i++)
    clear(d->busy, map_block(node, i, 0));
  if (node->indirect)
    clear(d->busy, node->indirect);
  node->size = node->indirect = 0;
  memset(node->direct, 0, sizeof(node->direct));
}
void retain(int id) { refs[id]++; }
void release(int id) {
  if (!--refs[id] && !d->nodes[id].links) {
    truncate_file(id);
    clear(d->used, id);
  }
}
int entry(int dir, int index, char *name) {
  Entry e;
  if (transfer(dir, index * sizeof(e), &e, sizeof(e), 0) != sizeof(e))
    return -1;
  memcpy(name, e.name, NAME_LEN);
  return e.id;
}
static int find(int dir, const char *name, int *slot) {
  char s[NAME_LEN];
  *slot = -1;
  for (int i = 0;; i++) {
    int v = entry(dir, i, s);
    if (v < 0) {
      if (*slot < 0)
        *slot = i;
      return -1;
    }
    if (!v && *slot < 0)
      *slot = i;
    if (v && !strcmp(s, name)) {
      *slot = i;
      return v;
    }
  }
}
int lookup(int base, const char *path) {
  if (!*path || strlen(path) >= 1024)
    return -1;
  char tmp[1024], *save;
  strcpy(tmp, path);
  int id = *path == '/' ? ROOT : base, slot;
  for (char *s = strtok_r(tmp, "/", &save); s; s = strtok_r(NULL, "/", &save)) {
    if (!is_dir(id))
      return -1;
    if (!strcmp(s, "."))
      continue;
    if (!strcmp(s, ".."))
      id = parent_of(id);
    else
      id = find(id, s, &slot);
  }
  return path[strlen(path) - 1] == '/' && !is_dir(id) ? -1 : id;
}
static int split(int base, const char *path, Entry *e) {
  const char *p = strrchr(path, '/'), *name = p ? p + 1 : path;
  if (!*name || strlen(name) >= NAME_LEN || !strcmp(name, ".") ||
      !strcmp(name, "..") || strlen(path) >= 1024)
    return -1;
  strcpy(e->name, name);
  if (!p)
    return base;
  char tmp[1024] = {0};
  memcpy(tmp, path, p - path + 1);
  return lookup(base, tmp);
}
int create_node(int base, const char *path, int dir) {
  Entry e = {0};
  int parent = split(base, path, &e), slot;
  if (!is_dir(parent) || find(parent, e.name, &slot) > 0)
    return -1;
  int id = alloc_bit(d->used, COUNT);
  if (!id)
    return -1;
  e.id = id;
  d->nodes[id] = (Inode){.dir = dir, .links = 1, .parent = parent};
  if (transfer(parent, slot * sizeof(e), &e, sizeof(e), 1) != sizeof(e)) {
    clear(d->used, id);
    return -1;
  }
  return id;
}
int unlink_node(int base, const char *path, int dir) {
  Entry e = {0};
  int parent = split(base, path, &e), slot;
  if (!is_dir(parent))
    return -1;
  int id = find(parent, e.name, &slot);
  if (id < 1 || is_dir(id) != dir)
    return -1;
  if (dir) {
    if (refs[id])
      return -1;
    for (int i = 0;; i++) {
      int v = entry(id, i, e.name);
      if (v < 0)
        break;
      if (v)
        return -1;
    }
  }
  memset(&e, 0, sizeof(e));
  if (transfer(parent, slot * sizeof(e), &e, sizeof(e), 1) != sizeof(e))
    return -1;
  d->nodes[id].links = 0;
  retain(id);
  release(id);
  return 0;
}
