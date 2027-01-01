/* confine() (<confine.h>): what a program that gave up its rights may still do,
 * and what it may not - each in a child. Ends with "conftest: N passed, M failed"
 * ("old system": one without the call). */
#define _GNU_SOURCE
#include <confine.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <netdb.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define D "/tmp/conftest.d"
static int *count;                                  /* passed, failed: shared with the children */
static void check(const char *what, int ok) {
	if (!ok) printf("  FAIL  %s (errno %d)\n", what, errno);
	__sync_fetch_and_add(&count[!ok], 1);
	fflush(stdout);
}
#define DENIED(what, call) do { errno = 0; long r_ = (long)(call); check(what, r_ == -1 && (errno == EACCES || errno == EPERM)); } while (0)

static void child(const char *name, void (*f)(void)) {
	int st = 0;
	fflush(stdout);
	pid_t p = fork();
	if (!p) { f(); fflush(stdout); _exit(0); }
	waitpid(p, &st, 0);
	if (st) printf("  (%s: status %x)\n", name, st);
	check(name, p > 0 && st == 0);
}
static int give_up(unsigned keep, const char *a, const char *b, const char *c) {
	const char *p[] = { a, b, c, NULL };
	return confine(keep, p);
}
static int put(const char *path, const char *text) {
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return -1;
	int ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
	close(fd);
	return ok ? 0 : -1;
}
static int has(const char *path, const char *text) {
	char b[64] = "";
	int fd = open(path, O_RDONLY);
	if (fd < 0) return 0;
	if (read(fd, b, sizeof(b) - 1) < 0) b[0] = 0;
	close(fd);
	return !strcmp(b, text);
}

static int fd_before;
static pid_t parent, other;
static void files(void) {
	struct stat st;
	check("gives up all but two folders", give_up(0, "r" D "/read", "w" D "/write", NULL) == 0);
	check("reads where it may read", has(D "/read/a", "a"));
	DENIED("does not write there", open(D "/read/a", O_WRONLY));
	DENIED("does not write there (both ways)", open(D "/read/a", O_RDWR));
	DENIED("makes nothing there", open(D "/read/new", O_WRONLY | O_CREAT, 0600));
	DENIED("removes nothing there", unlink(D "/read/a"));
	DENIED("changes no mode there", chmod(D "/read/a", 0600));
	DENIED("changes no date there", utimensat(AT_FDCWD, D "/read/a", NULL, 0));
	check("writes where it may write", put(D "/write/new", "n") == 0 && has(D "/write/new", "n"));
	check("makes a folder there, and removes it", mkdir(D "/write/dir", 0700) == 0 && rmdir(D "/write/dir") == 0);
	check("renames there", rename(D "/write/new", D "/write/newer") == 0 && has(D "/write/newer", "n"));
	DENIED("moves nothing out", rename(D "/write/newer", D "/read/newer"));
	DENIED("moves nothing in", rename(D "/read/a", D "/write/a"));
	DENIED("no second name for what it may only read", link(D "/read/a", D "/write/a"));
	DENIED("nothing else is read", open(D "/secret", O_RDONLY));
	DENIED("nor looked at", stat(D "/secret", &st));
	DENIED("nor known to be there", stat(D "/nosuch", &st));
	DENIED("... with mkdir neither", mkdir(D "/secret", 0700));
	DENIED("... nor with O_EXCL", open(D "/secret", O_WRONLY | O_CREAT | O_EXCL, 0600));
	errno = 0;
	check("where it may look, a missing file is missing", stat(D "/read/nosuch", &st) == -1 && errno == ENOENT);
	errno = 0;
	check("a folder on the way to it is there already", mkdir(D, 0700) == -1 && errno == EEXIST);
	DENIED("nor through its own link", symlink(D "/secret", D "/write/l") == 0 ? open(D "/write/l", O_RDONLY) : 0);
	DENIED("nor through ..", open(D "/read/../secret", O_RDONLY));
	check("a folder on the way is there", stat(D, &st) == 0 && S_ISDIR(st.st_mode));
	DENIED("... and not listed", open(D, O_RDONLY | O_DIRECTORY));
	check("... unlike what it may read", opendir(D "/read") != NULL);
	DENIED("the system's users", open("/etc/passwd", O_RDONLY));
	check("what was open stays open", lseek(fd_before, 0, SEEK_SET) == 0 && read(fd_before, (char[4]){0}, 4) == 1);
	DENIED("... and gives no right over the file", fchmod(fd_before, 0600));
	check("/dev/null and /dev/urandom", open("/dev/null", O_RDWR) >= 0 && open("/dev/urandom", O_RDONLY) >= 0);
	DENIED("no new terminal", open("/dev/ptmx", O_RDWR));
	check("/proc: itself", open("/proc/self/status", O_RDONLY) >= 0 && open("/proc/meminfo", O_RDONLY) >= 0);
	char t[64];
	snprintf(t, sizeof(t), "/proc/%d/status", (int)getppid());
	DENIED("/proc: not its parent", open(t, O_RDONLY));
	DENIED("/proc: not who else is there", open("/proc", O_RDONLY | O_DIRECTORY));
	DENIED("/proc: no order to the system", open("/proc/clock", O_WRONLY));
}

static void net(void) {
	check("keeps nothing", give_up(0, NULL, NULL, NULL) == 0);
	DENIED("no TCP", socket(AF_INET, SOCK_STREAM, 0));
	DENIED("no UDP", socket(AF_INET, SOCK_DGRAM, 0));
	DENIED("no IPv6", socket(AF_INET6, SOCK_STREAM, 0));
	int sv[2];
	char c = 0;
	check("a pair of its own", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && write(sv[0], "x", 1) == 1 && read(sv[1], &c, 1) == 1 && c == 'x');
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int s = socket(AF_UNIX, SOCK_STREAM, 0);
	memcpy(a.sun_path, "\0conftest", 9);
	DENIED("no socket everybody finds", bind(s, (struct sockaddr *)&a, sizeof(sa_family_t) + 9));
	DENIED("... nor another's", connect(s, (struct sockaddr *)&a, sizeof(sa_family_t) + 9));
	strcpy(a.sun_path, D "/sock");
	DENIED("... by a path neither", connect(s, (struct sockaddr *)&a, sizeof(a)));
	errno = 0;
	void *m = shmat(shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600), NULL, 0);
	check("no System V memory", m == (void *)-1 && errno);
	DENIED("no shared memory by name", shm_open("/conftest", O_RDWR | O_CREAT, 0600));
	DENIED("no program started", execl("/bin/true", "true", (char *)NULL));
	DENIED("nobody else", setuid(0));
	DENIED("no group", setgroups(0, NULL));
}
static void udp(void) {
	check("keeps datagrams", give_up(CONFINE_UDP, NULL, NULL, NULL) == 0);
	DENIED("no TCP with them", socket(AF_INET, SOCK_STREAM, 0));
	check("UDP", socket(AF_INET, SOCK_DGRAM, 0) >= 0);
}

static void code(void) {
	void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	check("keeps nothing", give_up(0, NULL, NULL, NULL) == 0);
	check("no code made", m != MAP_FAILED && mprotect(m, 4096, PROT_READ | PROT_EXEC) == -1);
	check("... nor mapped", mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED);
	check("memory as before", mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED);
}
static void jit(void) {
	unsigned char *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	check("keeps code it makes", give_up(CONFINE_JIT, NULL, NULL, NULL) == 0);
	memcpy(m, "\xb8\x2a\x00\x00\x00\xc3", 6);           /* mov eax, 42; ret */
	check("... and runs it", mprotect(m, 4096, PROT_READ | PROT_EXEC) == 0 && ((int (*)(void))m)() == 42);
}

static volatile sig_atomic_t heard;
static void hear(int s) { (void)s; heard++; }
static void *thread(void *p) { return p; }
static void others(void) {
	check("keeps nothing", give_up(0, NULL, NULL, NULL) == 0);
	DENIED("no signal to its parent", kill(parent, 0));
	DENIED("... nor to another", kill(other, SIGKILL));
	signal(SIGUSR1, hear);
	check("one to itself", kill(getpid(), SIGUSR1) == 0 && heard == 1 && raise(SIGUSR1) == 0 && heard == 2);
	pid_t k = fork();
	if (!k) { pause(); _exit(0); }
	int st = 0;
	check("and to its child", k > 0 && kill(k, SIGTERM) == 0 && waitpid(k, &st, 0) == k && WIFSIGNALED(st));
	pthread_t t;
	void *r = NULL;
	check("threads", pthread_create(&t, NULL, thread, &t) == 0 && pthread_join(t, &r) == 0 && r == &t);
}

static void again(void) {
	check("first", give_up(CONFINE_NET, "w" D "/write", "r" D "/read", NULL) == 0);
	check("then more", give_up(CONFINE_NET | CONFINE_UDP | CONFINE_JIT, "r" D "/write", "w" D, NULL) == 0);
	check("reads what both say", has(D "/read/a", "a") && has(D "/write/newer", "n"));
	DENIED("writes what one of them does not", open(D "/read/a", O_WRONLY));
	check("... writes what both do", put(D "/write/again", "x") == 0);
	DENIED("nothing came back", open(D "/secret", O_RDONLY));
	check("... nor code", mprotect(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), 4096, PROT_EXEC) == -1);
	check("the network both keep", socket(AF_INET, SOCK_STREAM, 0) >= 0);
	check("all of it given up", give_up(0, NULL, NULL, NULL) == 0);
	DENIED("nothing left", open(D "/read/a", O_RDONLY));
	DENIED("... no network", socket(AF_INET, SOCK_STREAM, 0));
	int n = 0;
	while (n < 100 && give_up(0, NULL, NULL, NULL) == 0) n++;
	check("not for ever", n > 4 && n < 100 && errno == E2BIG);
}

static void born(void) {
	check("keeps programs", give_up(CONFINE_EXEC, "x/bin", "x/apps", "x/system") == 0);
	int st;
	pid_t k = fork();
	if (!k) { execl("/bin/cat", "cat", D "/secret", (char *)NULL); _exit(99); }
	waitpid(k, &st, 0);
	check("what it starts has no more (no libraries: it does not even start)", WIFEXITED(st) ? WEXITSTATUS(st) != 0 : 1);
	DENIED("a program elsewhere", execl(D "/read/prog", "prog", (char *)NULL));
}
static void born2(void) {
	const char *p[] = { "x/bin", "x/apps", "x/system", "x/lib", "x/usr", "r" D "/read", NULL };
	int st;
	check("keeps programs and libraries", confine(CONFINE_EXEC, p) == 0);
	pid_t k = fork();
	if (!k) { execl("/bin/cat", "cat", D "/read/a", (char *)NULL); _exit(99); }
	waitpid(k, &st, 0);
	check("a program it starts runs", WIFEXITED(st) && WEXITSTATUS(st) == 0);
	k = fork();
	if (!k) { dup2(open("/dev/null", O_WRONLY), 2); execl("/bin/cat", "cat", D "/secret", (char *)NULL); _exit(99); }
	waitpid(k, &st, 0);
	check("... and has no more than it", WIFEXITED(st) && WEXITSTATUS(st) == 1);
}

static void wrong(void) {
	errno = 0; check("no such letter", give_up(0, "q/tmp", NULL, NULL) == -1 && errno == EINVAL);
	char cwd[256];
	check("a path from where it is", chdir(D) == 0 && give_up(0, "rread", NULL, NULL) == 0 && getcwd(cwd, sizeof(cwd)) && has(D "/read/a", "a") && !has(D "/secret", "s"));
}

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	count = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	pid_t p = fork();
	if (!p) _exit(confine(0, NULL) != 0 && errno == ENOSYS);
	int st;
	waitpid(p, &st, 0);
	if (st) { printf("conftest: 0 passed, 0 failed (old system)\n"); return 0; }
	if (system("rm -rf " D)) {}
	mkdir(D, 0755); mkdir(D "/read", 0755); mkdir(D "/write", 0755);
	put(D "/read/a", "a"); put(D "/secret", "s"); put(D "/read/prog", "#!/bin/sh\n"); chmod(D "/read/prog", 0755);
	int s = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strcpy(a.sun_path, D "/sock");
	check("(a socket to connect to)", bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(s, 1) == 0);
	fd_before = open(D "/secret", O_RDONLY);
	parent = getpid();
	if (!(other = fork())) { pause(); _exit(0); }
	child("files", files);
	child("network", net);
	child("datagrams", udp);
	child("code", code);
	child("a JIT", jit);
	child("others", others);
	child("again", again);
	child("its children", born);
	child("its programs", born2);
	child("what is wrong", wrong);
	check("who did not ask has all its rights", has(D "/secret", "s") && kill(other, 0) == 0);
	kill(other, SIGKILL);
	waitpid(other, &st, 0);
	if (system("rm -rf " D)) {}
	printf("conftest: %d passed, %d failed\n", count[0], count[1]);
	return count[1] != 0;
}
