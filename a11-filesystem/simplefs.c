/* simplefs.c - in-memory FFS-like filesystem with ACLs, encryption and a
 *              tamper-evident operation log.
 * Author: Mali Glemaud-Thesee
 *
 * Build: gcc -Wall -Wextra -O2 -o fs_test simplefs.c fs_test.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "simplefs.h"

/* ------------------------------------------------------------------ *
 * Helpers
 * ------------------------------------------------------------------ */

const char *fs_strerror(int code)
{
	switch (code) {
	case FS_OK:       return "ok";
	case FS_ENOENT:   return "no such file";
	case FS_EACCES:   return "permission denied";
	case FS_ENOSPC:   return "no space left";
	case FS_EINVAL:   return "invalid argument";
	case FS_ETOOBIG:  return "file too large";
	default:          return "unknown error";
	}
}

/* Per-file keystream. This is a toy cipher, not real encryption: the
 * keystream is a deterministic function of the file key and the byte
 * offset, so anyone who can read this source can decrypt the blocks.
 * It stands in for AES only to show where encryption sits in the I/O
 * path. The report discusses the difference.
 */
static unsigned char keystream(int key, int pos)
{
	unsigned int v = (unsigned int)key * 2654435761u + (unsigned int)pos * 40503u;

	return (unsigned char)((v >> 13) ^ 0x55);
}

/* FNV-1a over the operation text and the timestamp. Unlike the handout's
 * `inode->id ^ timestamp`, this covers the log message itself, so editing
 * the text of an entry changes the hash.
 */
unsigned int log_hash(const char *op, time_t ts)
{
	unsigned int h = 2166136261u;
	const unsigned char *p;
	unsigned long long t = (unsigned long long)ts;
	int i;

	for (p = (const unsigned char *)op; *p; p++) {
		h ^= *p;
		h *= 16777619u;
	}
	for (i = 0; i < 8; i++) {
		h ^= (unsigned int)((t >> (i * 8)) & 0xffu);
		h *= 16777619u;
	}
	return h;
}

static void log_op(struct simplefs *fs, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

#include <stdarg.h>

static void log_op(struct simplefs *fs, const char *fmt, ...)
{
	struct log_entry *e = &fs->logs[fs->log_count % MAX_LOGS];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(e->operation, MAX_NAME, fmt, ap);
	va_end(ap);

	e->timestamp = time(NULL);
	e->hash = log_hash(e->operation, e->timestamp);
	fs->log_count++;
}

/* ------------------------------------------------------------------ *
 * Permission checking  (coding task 2: group ACLs)
 * ------------------------------------------------------------------ */

/* The handout tested inode->permissions[4] for 'r'. Index 4 is the group
 * WRITE position, so for a string like "rw-r--r--" the test could never
 * succeed and every non-owner was refused regardless of the mode bits.
 * The owner/group/other triples live at offsets 0, 3 and 6.
 */
static int perm_ok(const struct inode *in, struct cred who, char want)
{
	int base, off;

	/* uid 0 bypasses the checks, exactly as a Unix superuser does.
	 * This is deliberate and is the escalation path discussed in the report.
	 */
	if (who.uid == 0)
		return 1;

	if (in->owner_uid == who.uid)
		base = P_OWNER;
	else if (in->owner_gid == who.gid)
		base = P_GROUP;
	else
		base = P_OTHER;

	off = (want == 'r') ? 0 : (want == 'w') ? 1 : 2;
	return in->permissions[base + off] == want;
}

/* ------------------------------------------------------------------ *
 * Block and inode allocation
 * ------------------------------------------------------------------ */

static int alloc_block(struct simplefs *fs)
{
	int i;

	for (i = 0; i < MAX_BLOCKS; i++) {
		if (!fs->block_used[i]) {
			fs->block_used[i] = 1;
			memset(fs->blocks[i], 0, BLOCK_SIZE);
			fs->block_count++;
			return i;
		}
	}
	return -1;
}

static void free_block(struct simplefs *fs, int b)
{
	/* block 0 is the reserved superblock and is never freed */
	if (b <= 0 || b >= MAX_BLOCKS || !fs->block_used[b])
		return;
	fs->block_used[b] = 0;
	fs->block_count--;
}

static struct inode *alloc_inode(struct simplefs *fs)
{
	int i;

	for (i = 0; i < MAX_INODES; i++) {
		if (!fs->inodes[i].in_use) {
			struct inode *in = &fs->inodes[i];

			memset(in, 0, sizeof(*in));
			in->id = i;
			in->in_use = 1;
			in->indirect = -1;
			fs->inode_count++;
			return in;
		}
	}
	return NULL;
}

static struct dir_entry *alloc_dirent(struct simplefs *fs)
{
	int i;

	for (i = 0; i < MAX_INODES; i++) {
		if (!fs->directory[i].in_use) {
			struct dir_entry *d = &fs->directory[i];

			memset(d, 0, sizeof(*d));
			d->in_use = 1;
			d->inode_id = -1;
			fs->dir_count++;
			return d;
		}
	}
	return NULL;
}

/* ------------------------------------------------------------------ *
 * Block mapping  (coding task 1: indirect blocks)
 * ------------------------------------------------------------------ */

/* Logical block number -> physical block, or -1 when unmapped. */
static int bmap(struct simplefs *fs, const struct inode *in, int lbn)
{
	const int *tbl;

	if (lbn < 0)
		return -1;
	if (lbn < N_DIRECT)
		return in->blocks[lbn];

	if (in->indirect < 0)
		return -1;
	if (lbn - N_DIRECT >= PTRS_PER_BLOCK)
		return -1;

	tbl = (const int *)(const void *)fs->blocks[in->indirect];
	return tbl[lbn - N_DIRECT];
}

static int bmap_alloc(struct simplefs *fs, struct inode *in, int lbn)
{
	int b;
	int *tbl;

	if (lbn < 0 || lbn >= MAX_FILE_BLOCKS)
		return -1;

	if (lbn < N_DIRECT) {
		if (in->blocks[lbn] == 0 || !fs->block_used[in->blocks[lbn]]) {
			b = alloc_block(fs);
			if (b < 0)
				return -1;
			in->blocks[lbn] = b;
		}
		return in->blocks[lbn];
	}

	if (in->indirect < 0) {
		b = alloc_block(fs);
		if (b < 0)
			return -1;
		in->indirect = b;
	}

	tbl = (int *)(void *)fs->blocks[in->indirect];
	if (tbl[lbn - N_DIRECT] == 0) {
		b = alloc_block(fs);
		if (b < 0)
			return -1;
		tbl[lbn - N_DIRECT] = b;
	}
	return tbl[lbn - N_DIRECT];
}

static void free_file_blocks(struct simplefs *fs, struct inode *in)
{
	int i;

	for (i = 0; i < N_DIRECT; i++) {
		if (in->blocks[i]) {
			free_block(fs, in->blocks[i]);
			in->blocks[i] = 0;
		}
	}
	if (in->indirect >= 0) {
		int *tbl = (int *)(void *)fs->blocks[in->indirect];

		for (i = 0; i < PTRS_PER_BLOCK; i++)
			if (tbl[i])
				free_block(fs, tbl[i]);
		free_block(fs, in->indirect);
		in->indirect = -1;
	}
}

/* ------------------------------------------------------------------ *
 * Directory lookup, with soft-link resolution
 * ------------------------------------------------------------------ */

static struct dir_entry *find_entry(struct simplefs *fs, const char *name)
{
	int i;

	for (i = 0; i < MAX_INODES; i++)
		if (fs->directory[i].in_use &&
		    strcmp(fs->directory[i].name, name) == 0)
			return &fs->directory[i];
	return NULL;
}

#define MAX_LINK_DEPTH 8

/* Resolve a name to an inode, following soft links.
 * The handout never resolved link_path at all: a soft-link entry kept
 * inode_id 0 from the memset, so reading one silently returned inode 0's
 * contents - which happened to be the right file in the sample test, and
 * would be the wrong file in any other case.
 */
static struct inode *resolve(struct simplefs *fs, const char *name, int *err)
{
	const char *cur = name;
	int depth;

	for (depth = 0; depth < MAX_LINK_DEPTH; depth++) {
		struct dir_entry *d = find_entry(fs, cur);

		if (!d) {
			*err = FS_ENOENT;
			return NULL;
		}
		if (!d->is_soft_link) {
			if (d->inode_id < 0 || !fs->inodes[d->inode_id].in_use) {
				*err = FS_ENOENT;
				return NULL;
			}
			*err = FS_OK;
			return &fs->inodes[d->inode_id];
		}
		cur = d->link_path;          /* dangling or looping links end here */
	}
	*err = FS_EINVAL;                    /* too many levels of symbolic links */
	return NULL;
}

/* ------------------------------------------------------------------ *
 * Data transfer
 * ------------------------------------------------------------------ */

static int store_data(struct simplefs *fs, struct inode *in,
		      const unsigned char *data, int len)
{
	int off = 0;

	if (len < 0)
		return FS_EINVAL;
	if (len > MAX_FILE_BLOCKS * BLOCK_SIZE)
		return FS_ETOOBIG;

	free_file_blocks(fs, in);

	while (off < len) {
		int lbn = off / BLOCK_SIZE;
		int within = off % BLOCK_SIZE;
		int n = BLOCK_SIZE - within;
		int phys, i;

		if (n > len - off)
			n = len - off;

		phys = bmap_alloc(fs, in, lbn);
		if (phys < 0) {
			free_file_blocks(fs, in);
			return FS_ENOSPC;
		}
		for (i = 0; i < n; i++)
			fs->blocks[phys][within + i] =
				(char)(data[off + i] ^ keystream(in->key, off + i));
		off += n;
	}
	in->size = len;
	return FS_OK;
}

static int load_data(struct simplefs *fs, const struct inode *in,
		     char *buf, int max_len)
{
	int off = 0, want = in->size;

	if (max_len <= 0)
		return FS_EINVAL;
	if (want > max_len - 1)              /* leave room for the terminator */
		want = max_len - 1;

	while (off < want) {
		int lbn = off / BLOCK_SIZE;
		int within = off % BLOCK_SIZE;
		int n = BLOCK_SIZE - within;
		int phys, i;

		if (n > want - off)
			n = want - off;

		phys = bmap(fs, in, lbn);
		if (phys < 0)
			break;
		for (i = 0; i < n; i++)
			buf[off + i] = (char)(fs->blocks[phys][within + i] ^
					      keystream(in->key, off + i));
		off += n;
	}
	buf[off] = '\0';
	return off;
}

/* ------------------------------------------------------------------ *
 * Public operations
 * ------------------------------------------------------------------ */

void init_fs(struct simplefs *fs)
{
	int i;

	memset(fs, 0, sizeof(*fs));
	for (i = 0; i < MAX_INODES; i++) {
		fs->inodes[i].indirect = -1;
		fs->directory[i].inode_id = -1;
	}
	/* Reserve block 0 as the superblock. This mirrors a real layout and
	 * also removes an ambiguity: a 0 in blocks[] or in an indirect table
	 * means "unallocated", so block 0 must never be handed to a file.
	 * Without this the first block of every file leaked on rewrite.
	 */
	fs->block_used[0] = 1;
	fs->block_count = 1;
}

int create_file(struct simplefs *fs, const char *name, const char *permissions,
		struct cred who, const void *data, int len)
{
	struct inode *in;
	struct dir_entry *d;
	int rc;

	if (!name || !permissions || strlen(permissions) < 9)
		return FS_EINVAL;
	if (find_entry(fs, name))
		return FS_EINVAL;

	in = alloc_inode(fs);
	if (!in)
		return FS_ENOSPC;

	snprintf(in->permissions, PERM_LEN, "%s", permissions);
	in->ref_count = 1;
	in->owner_uid = who.uid;
	in->owner_gid = who.gid;
	in->timestamp = time(NULL);
	in->key = in->id * 7919 + 13;

	rc = store_data(fs, in, (const unsigned char *)data, len);
	if (rc != FS_OK) {
		in->in_use = 0;
		fs->inode_count--;
		return rc;
	}

	d = alloc_dirent(fs);
	if (!d) {
		free_file_blocks(fs, in);
		in->in_use = 0;
		fs->inode_count--;
		return FS_ENOSPC;
	}
	snprintf(d->name, MAX_NAME, "%s", name);
	d->inode_id = in->id;
	d->is_soft_link = 0;

	log_op(fs, "CREATE %s inode=%d uid=%d gid=%d mode=%s size=%d",
	       name, in->id, who.uid, who.gid, in->permissions, len);
	return in->id;
}

int read_file(struct simplefs *fs, const char *name, struct cred who,
	      char *buffer, int max_len)
{
	struct inode *in;
	int err, n;

	in = resolve(fs, name, &err);
	if (!in) {
		log_op(fs, "READ-FAIL %s uid=%d (%s)", name, who.uid, fs_strerror(err));
		return err;
	}
	if (!perm_ok(in, who, 'r')) {
		log_op(fs, "READ-DENIED %s inode=%d uid=%d gid=%d",
		       name, in->id, who.uid, who.gid);
		return FS_EACCES;
	}

	n = load_data(fs, in, buffer, max_len);
	log_op(fs, "READ %s inode=%d uid=%d bytes=%d", name, in->id, who.uid, n);
	return n;
}

int write_file(struct simplefs *fs, const char *name, struct cred who,
	       const void *data, int len)
{
	struct inode *in;
	int err, rc;

	in = resolve(fs, name, &err);
	if (!in) {
		log_op(fs, "WRITE-FAIL %s uid=%d (%s)", name, who.uid, fs_strerror(err));
		return err;
	}
	if (!perm_ok(in, who, 'w')) {
		log_op(fs, "WRITE-DENIED %s inode=%d uid=%d gid=%d",
		       name, in->id, who.uid, who.gid);
		return FS_EACCES;
	}

	rc = store_data(fs, in, (const unsigned char *)data, len);
	if (rc != FS_OK)
		return rc;
	in->timestamp = time(NULL);
	log_op(fs, "WRITE %s inode=%d uid=%d bytes=%d", name, in->id, who.uid, len);
	return len;
}

int delete_file(struct simplefs *fs, const char *name, struct cred who)
{
	struct dir_entry *d = find_entry(fs, name);
	struct inode *in;

	if (!d) {
		log_op(fs, "DELETE-FAIL %s uid=%d (no such file)", name, who.uid);
		return FS_ENOENT;
	}

	if (d->is_soft_link) {               /* removing a symlink never touches a target */
		memset(d, 0, sizeof(*d));
		d->inode_id = -1;
		fs->dir_count--;
		log_op(fs, "DELETE softlink %s uid=%d", name, who.uid);
		return FS_OK;
	}

	in = &fs->inodes[d->inode_id];
	if (!perm_ok(in, who, 'w')) {
		log_op(fs, "DELETE-DENIED %s inode=%d uid=%d", name, in->id, who.uid);
		return FS_EACCES;
	}

	in->ref_count--;
	memset(d, 0, sizeof(*d));
	d->inode_id = -1;
	fs->dir_count--;

	if (in->ref_count <= 0) {
		int id = in->id;

		free_file_blocks(fs, in);
		in->in_use = 0;
		fs->inode_count--;
		log_op(fs, "DELETE %s inode=%d uid=%d refs=0 blocks freed",
		       name, id, who.uid);
	} else {
		log_op(fs, "UNLINK %s inode=%d uid=%d refs=%d remaining",
		       name, in->id, who.uid, in->ref_count);
	}
	return FS_OK;
}

int create_hard_link(struct simplefs *fs, const char *existing_name,
		     const char *new_name, struct cred who)
{
	struct dir_entry *src = find_entry(fs, existing_name);
	struct dir_entry *d;
	struct inode *in;

	if (!src || src->is_soft_link)
		return FS_ENOENT;
	if (find_entry(fs, new_name))
		return FS_EINVAL;

	in = &fs->inodes[src->inode_id];
	if (!perm_ok(in, who, 'w')) {
		log_op(fs, "LINK-DENIED %s uid=%d", existing_name, who.uid);
		return FS_EACCES;
	}

	d = alloc_dirent(fs);
	if (!d)
		return FS_ENOSPC;

	snprintf(d->name, MAX_NAME, "%s", new_name);
	d->inode_id = in->id;
	d->is_soft_link = 0;
	in->ref_count++;

	log_op(fs, "HARDLINK %s -> %s inode=%d refs=%d uid=%d",
	       new_name, existing_name, in->id, in->ref_count, who.uid);
	return FS_OK;
}

int create_soft_link(struct simplefs *fs, const char *existing_name,
		     const char *new_name, struct cred who)
{
	struct dir_entry *d;

	if (find_entry(fs, new_name))
		return FS_EINVAL;

	d = alloc_dirent(fs);
	if (!d)
		return FS_ENOSPC;

	snprintf(d->name, MAX_NAME, "%s", new_name);
	snprintf(d->link_path, MAX_NAME, "%s", existing_name);
	d->is_soft_link = 1;
	d->inode_id = -1;             /* a symlink owns no inode */

	log_op(fs, "SOFTLINK %s -> %s uid=%d", new_name, existing_name, who.uid);
	return FS_OK;
}

int set_group(struct simplefs *fs, const char *name, struct cred who, int gid)
{
	int err;
	struct inode *in = resolve(fs, name, &err);

	if (!in)
		return err;
	if (who.uid != 0 && in->owner_uid != who.uid)
		return FS_EACCES;

	in->owner_gid = gid;
	log_op(fs, "CHGRP %s inode=%d gid=%d uid=%d", name, in->id, gid, who.uid);
	return FS_OK;
}

/* Read one logical block. Used by the benchmark to time random access:
 * the inode maps a logical block number to a physical block in constant
 * time for the first 12 and with one extra lookup beyond that, regardless
 * of how far into the file the block sits.
 */
int read_block(struct simplefs *fs, const char *name, struct cred who,
	       int lbn, char *buf)
{
	struct inode *in;
	int err, phys, i, n;

	in = resolve(fs, name, &err);
	if (!in)
		return err;
	if (!perm_ok(in, who, 'r'))
		return FS_EACCES;

	phys = bmap(fs, in, lbn);
	if (phys < 0)
		return FS_ENOENT;

	n = in->size - lbn * BLOCK_SIZE;
	if (n > BLOCK_SIZE)
		n = BLOCK_SIZE;
	if (n < 0)
		n = 0;

	for (i = 0; i < n; i++)
		buf[i] = (char)(fs->blocks[phys][i] ^
				keystream(in->key, lbn * BLOCK_SIZE + i));
	return n;
}

/* Resolve a logical block to its physical block without copying data.
 * Used to time the mapping step alone, which is what differs between an
 * inode-based layout and a FAT chain.
 */
int map_block(struct simplefs *fs, const char *name, int lbn)
{
	int err;
	struct inode *in = resolve(fs, name, &err);

	if (!in)
		return err;
	return bmap(fs, in, lbn);
}

int stat_file(struct simplefs *fs, const char *name, struct inode *out)
{
	int err;
	struct inode *in = resolve(fs, name, &err);

	if (!in)
		return err;
	*out = *in;
	return FS_OK;
}

/* ------------------------------------------------------------------ *
 * Logging  (coding task 3: integrity verification)
 * ------------------------------------------------------------------ */

static int log_span(const struct simplefs *fs, int *start)
{
	if (fs->log_count <= MAX_LOGS) {
		*start = 0;
		return fs->log_count;
	}
	*start = fs->log_count % MAX_LOGS;   /* oldest surviving entry */
	return MAX_LOGS;
}

int verify_logs(struct simplefs *fs)
{
	int start, n, i, bad = 0;

	n = log_span(fs, &start);
	for (i = 0; i < n; i++) {
		const struct log_entry *e = &fs->logs[(start + i) % MAX_LOGS];

		if (log_hash(e->operation, e->timestamp) != e->hash)
			bad++;
	}
	return bad;
}

void print_logs(struct simplefs *fs)
{
	int start, n, i, bad = 0;

	n = log_span(fs, &start);
	printf("Filesystem Log (%d entries, %d total since boot)\n", n, fs->log_count);
	printf("%-5s %-10s %-9s %s\n", "#", "TIME", "INTEGRITY", "OPERATION");

	for (i = 0; i < n; i++) {
		const struct log_entry *e = &fs->logs[(start + i) % MAX_LOGS];
		unsigned int want = log_hash(e->operation, e->timestamp);
		int ok = (want == e->hash);
		struct tm tmv;
		char ts[16];

		if (!ok)
			bad++;
		localtime_r(&e->timestamp, &tmv);
		strftime(ts, sizeof(ts), "%H:%M:%S", &tmv);

		printf("%-5d %-10s %-9s %s\n", i, ts,
		       ok ? "ok" : "TAMPERED", e->operation);
	}
	if (bad)
		printf("\n  *** %d log entr%s failed integrity verification ***\n",
		       bad, bad == 1 ? "y" : "ies");
	else
		printf("\n  all %d entries verified\n", n);
}
