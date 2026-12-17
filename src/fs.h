#pragma once
#include <stddef.h>
#include <sys/types.h>
enum { BLOCK = 1024, DIRECT = 12, ROOT = 1, NAME_LEN = 60 };
int mount_disk(const char *path);
int sync_disk(void);
int lookup(int base, const char *path);
int create_node(int base, const char *path, int dir);
int unlink_node(int base, const char *path, int dir);
int is_dir(int id);
int parent_of(int id);
int entry(int dir, int index, char *name);
size_t length(int id);
void retain(int id);
void release(int id);
void truncate_file(int id);
ssize_t transfer(int id, size_t pos, void *buf, size_t n, int write_op);
int free_blocks(void);
