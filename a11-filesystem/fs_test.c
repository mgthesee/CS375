/* fs_test.c - user-space interface and test driver for simplefs
 * Author: Mali Glemaud-Thesee
 *
 * Build: gcc -Wall -Wextra -O2 -o fs_test simplefs.c fs_test.c
 * Run:   ./fs_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "simplefs.h"

#define BUFFER_SIZE 8192

static struct cred alice = { 1001, 2000 };   /* owner */
static struct cred bob   = { 1002, 2000 };   /* same group as alice */
static struct cred carol = { 1003, 3000 };   /* different group */
static struct cred root  = { 0,    0    };

static void banner(const char *s)
{
	printf("\n==============================================================\n");
	printf(" %s\n", s);
	printf("==============================================================\n");
}

static void show(const char *label, int rc, const char *buf)
{
	if (rc >= 0)
		printf("  %-34s -> \"%s\" (%d bytes)\n", label, buf, rc);
	else
		printf("  %-34s -> %s\n", label, fs_strerror(rc));
}

static double now_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}

/* ------------------------------------------------------------------ *
 * 1. Creation, encryption round trip
 * ------------------------------------------------------------------ */
static void test_create(struct simplefs *fs)
{
	char buf[BUFFER_SIZE];
	const char *msg = "Hello, Filesystem!";
	struct inode st;
	int rc;

	banner("1. FILE CREATION, ENCRYPTION AND READBACK");

	rc = create_file(fs, "file1.txt", "rw-r-----", alice, msg, (int)strlen(msg));
	printf("  create_file(\"file1.txt\", mode rw-r-----, uid 1001, gid 2000)\n");
	printf("  -> inode %d\n\n", rc);

	rc = read_file(fs, "file1.txt", alice, buf, sizeof(buf));
	show("read as owner (uid 1001)", rc, buf);

	stat_file(fs, "file1.txt", &st);
	printf("\n  inode %d: size=%d mode=%s uid=%d gid=%d refs=%d direct[0]=%d\n",
	       st.id, st.size, st.permissions, st.owner_uid, st.owner_gid,
	       st.ref_count, st.blocks[0]);

	printf("\n  plaintext            : %s\n", msg);
	printf("  stored on disk (hex) : ");
	{
		int i;
		char raw[64];
		int n = (int)strlen(msg);

		/* read the raw block bytes without going through the cipher */
		memcpy(raw, fs->blocks[st.blocks[0]], (size_t)n);
		for (i = 0; i < n && i < 18; i++)
			printf("%02x ", (unsigned char)raw[i]);
		printf("\n");
	}
	printf("  data is stored encrypted; read_file decrypts on the way out\n");
}

/* ------------------------------------------------------------------ *
 * 2. Access control: owner / group / other   (coding task 2)
 * ------------------------------------------------------------------ */
static void test_permissions(struct simplefs *fs)
{
	char buf[BUFFER_SIZE];
	int rc;

	banner("2. ACCESS CONTROL - OWNER, GROUP, OTHER (coding task 2)");
	printf("  file1.txt  mode rw-r-----  owner uid=1001  group gid=2000\n");
	printf("  owner may read+write, group may read, others get nothing\n\n");

	rc = read_file(fs, "file1.txt", alice, buf, sizeof(buf));
	show("alice  uid=1001 gid=2000 (owner)", rc, buf);

	rc = read_file(fs, "file1.txt", bob, buf, sizeof(buf));
	show("bob    uid=1002 gid=2000 (group)", rc, buf);

	rc = read_file(fs, "file1.txt", carol, buf, sizeof(buf));
	show("carol  uid=1003 gid=3000 (other)", rc, buf);

	printf("\n  write attempts:\n");
	rc = write_file(fs, "file1.txt", bob, "bob was here", 12);
	printf("  %-34s -> %s\n", "bob writes (group has r only)",
	       rc < 0 ? fs_strerror(rc) : "accepted");

	rc = write_file(fs, "file1.txt", alice, "Hello, Filesystem!", 18);
	printf("  %-34s -> %s\n", "alice writes (owner has rw)",
	       rc < 0 ? fs_strerror(rc) : "accepted");

	printf("\n  superuser:\n");
	rc = read_file(fs, "file1.txt", root, buf, sizeof(buf));
	show("root   uid=0 (bypasses every check)", rc, buf);

	printf("\n  moving the file into carol's group with chgrp:\n");
	set_group(fs, "file1.txt", alice, 3000);
	rc = read_file(fs, "file1.txt", carol, buf, sizeof(buf));
	show("carol after chgrp to gid=3000", rc, buf);
	rc = read_file(fs, "file1.txt", bob, buf, sizeof(buf));
	show("bob is now 'other'", rc, buf);
	set_group(fs, "file1.txt", alice, 2000);     /* restore */
}

/* ------------------------------------------------------------------ *
 * 3 & 4. Hard and soft links
 * ------------------------------------------------------------------ */
static void test_links(struct simplefs *fs)
{
	char buf[BUFFER_SIZE];
	struct inode st;
	int rc;

	banner("3. HARD LINKS - TWO NAMES, ONE INODE");

	create_hard_link(fs, "file1.txt", "file1_hard.txt", alice);
	stat_file(fs, "file1.txt", &st);
	printf("  created hard link file1_hard.txt\n");
	printf("  file1.txt       -> inode %d\n", st.id);
	stat_file(fs, "file1_hard.txt", &st);
	printf("  file1_hard.txt  -> inode %d   (same inode, ref_count = %d)\n\n",
	       st.id, st.ref_count);

	rc = read_file(fs, "file1_hard.txt", alice, buf, sizeof(buf));
	show("read through the hard link", rc, buf);

	banner("4. SOFT LINKS - A NAME THAT HOLDS A PATH");

	create_soft_link(fs, "file1.txt", "file1_soft.txt", alice);
	printf("  created soft link file1_soft.txt -> file1.txt\n");
	stat_file(fs, "file1_soft.txt", &st);
	printf("  resolving file1_soft.txt reaches inode %d, ref_count still %d\n",
	       st.id, st.ref_count);
	printf("  (a soft link owns no inode and is not reference counted)\n\n");

	rc = read_file(fs, "file1_soft.txt", alice, buf, sizeof(buf));
	show("read through the soft link", rc, buf);

	create_soft_link(fs, "nowhere.txt", "broken.txt", alice);
	rc = read_file(fs, "broken.txt", alice, buf, sizeof(buf));
	show("soft link to a missing target", rc, buf);
}

/* ------------------------------------------------------------------ *
 * 5. Deletion and reference counting
 * ------------------------------------------------------------------ */
static void test_delete(struct simplefs *fs)
{
	char buf[BUFFER_SIZE];
	struct inode st;
	int rc;

	banner("5. DELETION AND REFERENCE COUNTING");

	stat_file(fs, "file1.txt", &st);
	printf("  before: inode %d has ref_count %d (file1.txt, file1_hard.txt)\n",
	       st.id, st.ref_count);
	printf("  blocks in use: %d\n\n", fs->block_count);

	printf("  deleting the ORIGINAL name file1.txt...\n");
	delete_file(fs, "file1.txt", alice);

	stat_file(fs, "file1_hard.txt", &st);
	printf("  inode %d survives with ref_count %d, blocks still %d\n\n",
	       st.id, st.ref_count, fs->block_count);

	rc = read_file(fs, "file1_hard.txt", alice, buf, sizeof(buf));
	show("hard link still readable", rc, buf);

	rc = read_file(fs, "file1_soft.txt", alice, buf, sizeof(buf));
	show("soft link now dangling", rc, buf);
	printf("\n  This is the asymmetry: the hard link kept the inode alive,\n");
	printf("  the soft link only stored the string \"file1.txt\" and broke.\n\n");

	printf("  deleting the last name file1_hard.txt...\n");
	delete_file(fs, "file1_hard.txt", alice);
	printf("  ref_count reached 0, blocks reclaimed: %d in use\n", fs->block_count);
}

/* ------------------------------------------------------------------ *
 * 6. Indirect blocks   (coding task 1)
 * ------------------------------------------------------------------ */
static void test_indirect(struct simplefs *fs)
{
	static char big[400 * BLOCK_SIZE];
	char buf[BUFFER_SIZE];
	struct inode st;
	int i, rc, nblocks;
	const int size = 300 * BLOCK_SIZE + 123;

	banner("6. INDIRECT BLOCKS - FILES LARGER THAN 12 BLOCKS (coding task 1)");

	for (i = 0; i < size; i++)
		big[i] = (char)('A' + (i % 26));

	printf("  direct pointers per inode : %d  (%d bytes)\n",
	       N_DIRECT, N_DIRECT * BLOCK_SIZE);
	printf("  pointers per indirect blk : %d\n", PTRS_PER_BLOCK);
	printf("  maximum file size         : %d bytes\n\n",
	       MAX_FILE_BLOCKS * BLOCK_SIZE);

	rc = create_file(fs, "big.dat", "rw-r--r--", alice, big, size);
	if (rc < 0) {
		printf("  create failed: %s\n", fs_strerror(rc));
		return;
	}
	stat_file(fs, "big.dat", &st);
	nblocks = (st.size + BLOCK_SIZE - 1) / BLOCK_SIZE;
	printf("  created big.dat: %d bytes = %d blocks\n", st.size, nblocks);
	printf("  direct[0..11] = ");
	for (i = 0; i < N_DIRECT; i++)
		printf("%d ", st.blocks[i]);
	printf("\n  indirect block = %d  (holds the remaining %d pointers)\n\n",
	       st.indirect, nblocks - N_DIRECT);

	/* verify a direct block, an indirect one, and the last partial block */
	rc = read_block(fs, "big.dat", alice, 0, buf);
	printf("  block    0 (direct)   : %d bytes, first 8 = %.8s\n", rc, buf);
	rc = read_block(fs, "big.dat", alice, 11, buf);
	printf("  block   11 (direct)   : %d bytes, first 8 = %.8s\n", rc, buf);
	rc = read_block(fs, "big.dat", alice, 12, buf);
	printf("  block   12 (indirect) : %d bytes, first 8 = %.8s\n", rc, buf);
	rc = read_block(fs, "big.dat", alice, 299, buf);
	printf("  block  299 (indirect) : %d bytes, first 8 = %.8s\n", rc, buf);
	rc = read_block(fs, "big.dat", alice, 300, buf);
	printf("  block  300 (tail)     : %d bytes\n\n", rc);

	/* full-file integrity check */
	{
		int bad = 0, lbn;
		static char chk[BLOCK_SIZE];

		for (lbn = 0; lbn <= nblocks - 1; lbn++) {
			int n = read_block(fs, "big.dat", alice, lbn, chk);
			int j;

			for (j = 0; j < n; j++) {
				int off = lbn * BLOCK_SIZE + j;

				if (chk[j] != (char)('A' + (off % 26)))
					bad++;
			}
		}
		printf("  full read-back of all %d blocks: %d mismatched bytes\n",
		       nblocks, bad);
	}
}

/* ------------------------------------------------------------------ *
 * 7. Log integrity   (coding task 3)
 * ------------------------------------------------------------------ */
static void test_log_integrity(struct simplefs *fs)
{
	banner("7. SECURE LOG AND TAMPER DETECTION (coding task 3)");

	printf("  verifying the log as written: %d tampered entries\n\n",
	       verify_logs(fs));

	printf("  An attacker who was refused access wants to erase the\n");
	printf("  evidence, so they rewrite the denial as an ordinary read\n");
	printf("  and leave the stored hash untouched.\n\n");

	{
		int i, victim = -1;

		for (i = 0; i < fs->log_count && i < MAX_LOGS; i++)
			if (strncmp(fs->logs[i].operation, "READ-DENIED", 11) == 0) {
				victim = i;
				break;
			}
		if (victim < 0) {
			printf("  (no denied access in the log to tamper with)\n");
			return;
		}
		printf("  entry %d before : %s\n", victim, fs->logs[victim].operation);
		snprintf(fs->logs[victim].operation, MAX_NAME,
			 "READ file1.txt inode=0 uid=1003 bytes=18");
		printf("  entry %d after  : %s\n\n", victim, fs->logs[victim].operation);
	}

	printf("  re-verifying: %d tampered entr%s detected\n",
	       verify_logs(fs), verify_logs(fs) == 1 ? "y" : "ies");
	printf("  the stored hash no longer matches the text, so the forged\n");
	printf("  row is flagged in the log below\n");
}

/* ------------------------------------------------------------------ *
 * 8. Performance: sequential vs random, FFS vs FAT
 * ------------------------------------------------------------------ */
static int fat_next[MAX_BLOCKS];

static int fat_lookup(int head, int lbn)
{
	int b = head, i;

	for (i = 0; i < lbn && b >= 0; i++)   /* FAT must walk the chain */
		b = fat_next[b];
	return b;
}

static void test_performance(struct simplefs *fs)
{
	static char buf[BUFFER_SIZE];
	const int nblocks = 300;
	const int iters = 50000;
	int i, sink = 0;
	double t0, seq, rnd;
	static int order[50000];

	banner("8. PERFORMANCE - SEQUENTIAL VS RANDOM ACCESS");

	for (i = 0; i < MAX_BLOCKS; i++)
		fat_next[i] = (i + 1 < MAX_BLOCKS) ? i + 1 : -1;

	srand(12345);
	for (i = 0; i < iters; i++)
		order[i] = rand() % nblocks;

	/* ---- full block reads: does access order matter? ---- */
	t0 = now_ns();
	for (i = 0; i < iters; i++)
		sink += read_block(fs, "big.dat", alice, i % nblocks, buf);
	seq = (now_ns() - t0) / iters;

	t0 = now_ns();
	for (i = 0; i < iters; i++)
		sink += read_block(fs, "big.dat", alice, order[i], buf);
	rnd = (now_ns() - t0) / iters;

	printf("  %d iterations over a %d-block file (1.2 MB)\n\n", iters, nblocks);
	printf("  (a) whole-block read, including decryption of 4096 bytes\n\n");
	printf("      %-40s %10s\n", "access pattern", "ns/block");
	printf("      %-40s %10s\n", "----------------------------------------",
	       "--------");
	printf("      %-40s %10.1f\n", "sequential", seq);
	printf("      %-40s %10.1f\n", "random", rnd);
	printf("      %-40s %10.2fx\n", "random / sequential", rnd / seq);
	printf("\n      Nearly identical: with an inode the position of a block\n");
	printf("      in the file does not affect the cost of reaching it.\n");

	/* ---- lookup cost alone: inode map vs FAT chain ---- */
	printf("\n  (b) block lookup only, no data copied\n\n");
	printf("      %-14s %14s %14s %12s\n",
	       "logical block", "FFS (ns)", "FAT (ns)", "FAT/FFS");
	printf("      %-14s %14s %14s %12s\n",
	       "-------------", "--------", "--------", "-------");

	{
		int probes[] = { 0, 11, 12, 100, 299 };
		size_t p;

		for (p = 0; p < sizeof(probes) / sizeof(probes[0]); p++) {
			int lbn = probes[p];
			double ffs_ns, fat_ns;
			const char *note;

			t0 = now_ns();
			for (i = 0; i < iters; i++)
				sink += map_block(fs, "big.dat", lbn);
			ffs_ns = (now_ns() - t0) / iters;

			t0 = now_ns();
			for (i = 0; i < iters; i++)
				sink += fat_lookup(0, lbn);
			fat_ns = (now_ns() - t0) / iters;

			note = (lbn < N_DIRECT) ? "direct" : "indirect";
			printf("      %-5d %-8s %14.1f %14.1f %11.1fx\n",
			       lbn, note, ffs_ns, fat_ns, fat_ns / ffs_ns);
		}
	}
	printf("\n      FFS is flat: one array index for the first 12 blocks and\n");
	printf("      one extra dereference beyond that. FAT grows linearly with\n");
	printf("      the block index because the chain must be walked from the\n");
	printf("      start of the file on every access.\n");
	printf("\n  checksum %d\n", sink != 0);
}

/* ------------------------------------------------------------------ */
int main(void)
{
	struct simplefs *fs;

	/* struct simplefs is about 4 MB, mostly the block array. The handout
	 * declared it as a local, which puts 4 MB on an 8 MB stack.
	 */
	fs = malloc(sizeof(*fs));
	if (!fs) {
		perror("malloc");
		return 1;
	}
	init_fs(fs);

	printf("simplefs - in-memory FFS-like filesystem\n");
	printf("block size %d, %d blocks, %d inodes, %d direct pointers\n",
	       BLOCK_SIZE, MAX_BLOCKS, MAX_INODES, N_DIRECT);
	printf("image size %.1f MB\n", sizeof(*fs) / 1048576.0);

	test_create(fs);
	test_permissions(fs);
	test_links(fs);
	test_delete(fs);
	test_indirect(fs);
	test_log_integrity(fs);
	test_performance(fs);

	banner("9. FULL OPERATION LOG");
	print_logs(fs);

	free(fs);
	return 0;
}
