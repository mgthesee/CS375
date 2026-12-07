/* simplefs.h - shared declarations for the simplified FFS-like filesystem
 * Author: Mali Glemaud-Thesee
 *
 * The handout declared struct simplefs a second time inside fs_test.c, which
 * cannot compile: struct inode, struct dir_entry and struct log_entry are
 * defined only in simplefs.c, so the members have incomplete type there.
 * One header shared by both translation units fixes that and guarantees the
 * two files agree on every layout.
 */
#ifndef SIMPLEFS_H
#define SIMPLEFS_H

#include <time.h>

#define BLOCK_SIZE   4096
#define MAX_BLOCKS   1024
#define MAX_INODES   128
#define MAX_NAME     256
#define MAX_LOGS     100

#define N_DIRECT     12
#define PTRS_PER_BLOCK (BLOCK_SIZE / (int)sizeof(int))
#define MAX_FILE_BLOCKS (N_DIRECT + PTRS_PER_BLOCK)

#define PERM_LEN     10          /* "rwxr-xr-x" + NUL */

/* permission string indices: owner 0-2, group 3-5, other 6-8 */
#define P_OWNER 0
#define P_GROUP 3
#define P_OTHER 6

struct inode {
	int    id;
	int    size;                  /* bytes */
	char   permissions[PERM_LEN]; /* e.g. "rw-r-----" */
	int    ref_count;             /* hard links pointing here */
	int    blocks[N_DIRECT];      /* direct pointers */
	int    indirect;              /* block holding PTRS_PER_BLOCK more, -1 if unused */
	int    owner_uid;
	int    owner_gid;             /* group ACL (coding task 2) */
	int    key;                   /* per-file keystream seed */
	int    in_use;
	time_t timestamp;
};

struct dir_entry {
	char name[MAX_NAME];
	int  inode_id;                /* -1 for a soft link */
	int  is_soft_link;
	char link_path[MAX_NAME];
	int  in_use;
};

struct log_entry {
	char         operation[MAX_NAME];
	time_t       timestamp;
	unsigned int hash;
};

struct simplefs {
	char  blocks[MAX_BLOCKS][BLOCK_SIZE];
	char  block_used[MAX_BLOCKS];
	struct inode     inodes[MAX_INODES];
	struct dir_entry directory[MAX_INODES];
	struct log_entry logs[MAX_LOGS];
	int block_count;
	int inode_count;
	int dir_count;
	int log_count;
};

/* a process identity, so permission checks have a uid and a gid */
struct cred {
	int uid;
	int gid;
};

void init_fs(struct simplefs *fs);

int  create_file(struct simplefs *fs, const char *name, const char *permissions,
		 struct cred who, const void *data, int len);
int  read_file(struct simplefs *fs, const char *name, struct cred who,
	       char *buffer, int max_len);
int  write_file(struct simplefs *fs, const char *name, struct cred who,
		const void *data, int len);
int  delete_file(struct simplefs *fs, const char *name, struct cred who);

int  create_hard_link(struct simplefs *fs, const char *existing_name,
		      const char *new_name, struct cred who);
int  create_soft_link(struct simplefs *fs, const char *existing_name,
		      const char *new_name, struct cred who);

int  set_group(struct simplefs *fs, const char *name, struct cred who, int gid);
int  stat_file(struct simplefs *fs, const char *name, struct inode *out);
int  read_block(struct simplefs *fs, const char *name, struct cred who,
		int lbn, char *buf);
int  map_block(struct simplefs *fs, const char *name, int lbn);

void print_logs(struct simplefs *fs);
int  verify_logs(struct simplefs *fs);         /* returns number of tampered entries */
unsigned int log_hash(const char *op, time_t ts);

const char *fs_strerror(int code);

/* error codes */
#define FS_OK          0
#define FS_ENOENT     -1
#define FS_EACCES     -2
#define FS_ENOSPC     -3
#define FS_EINVAL     -4
#define FS_ETOOBIG    -5

#endif /* SIMPLEFS_H */
