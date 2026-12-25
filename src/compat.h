#ifndef TINYADBD_COMPAT_H
#define TINYADBD_COMPAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <asm/unistd.h>

#if defined(__NR_io_setup) && defined(__NR_io_submit) && defined(__NR_io_getevents) && defined(__NR_io_destroy)
#include <linux/aio_abi.h>
#define TINYADBD_USB_AIO 1
#endif

#ifdef TINYADBD_NOLIBC

#include <asm/errno.h>
#include <asm/fcntl.h>
#include <asm/ioctls.h>
#include <asm/signal.h>
#include <asm/termios.h>
#include <linux/mman.h>
#include <linux/poll.h>
#include <linux/reboot.h>
#include <linux/stat.h>
#include <linux/wait.h>

typedef long ssize_t;
typedef int pid_t;
typedef uint32_t mode_t;

#ifndef AT_FDCWD
#define AT_FDCWD (-100)
#endif
#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif
#ifndef AT_SYMLINK_NOFOLLOW
#define AT_SYMLINK_NOFOLLOW 0x100
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 02000000
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 00004000
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 00200000
#endif
#ifndef S_IFMT
#define S_IFMT   0170000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_IFLNK  0120000
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#endif
#ifndef WIFEXITED
#define WIFEXITED(s)   (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) & 0xff00) >> 8)
#define WIFSIGNALED(s) (((signed char)(((s) & 0x7f) + 1) >> 1) > 0)
#define WTERMSIG(s)    ((s) & 0x7f)
#endif

extern char **ta_environ;
extern int ta_last_errno;

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#else /* glibc / standard libc */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <linux/reboot.h>

extern char **environ;
#define ta_environ environ

#endif /* TINYADBD_NOLIBC */

struct ta_stat {
	uint64_t dev;
	uint64_t ino;
	uint32_t mode;
	uint32_t nlink;
	uint32_t uid;
	uint32_t gid;
	uint64_t size;
	int64_t atime;
	int64_t mtime;
	int64_t ctime;
};

struct ta_winsize {
	uint16_t ws_row;
	uint16_t ws_col;
	uint16_t ws_xpixel;
	uint16_t ws_ypixel;
};

typedef int (*ta_dirent_cb)(int dirfd, const char *name, void *ctx);

/* Linux/glibc compatible 64-bit dev_t encoding */
static inline uint64_t ta_makedev(uint32_t maj, uint32_t min)
{
	return ((uint64_t)(maj & 0xfffff000U) << 32) |
	       ((uint64_t)(maj & 0x00000fffU) << 8) |
	       ((uint64_t)(min & 0xffffff00U) << 12) |
	       ((uint64_t)(min & 0x000000ffU));
}

/* String & memory helpers (available in both modes) */
static inline size_t ta_strlen(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

static inline int ta_strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static inline int ta_strncmp(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (a[i] != b[i] || !a[i])
			return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
	}
	return 0;
}

static inline const char *ta_strchr(const char *s, int c)
{
	for (; *s; s++) {
		if ((unsigned char)*s == (unsigned char)c)
			return s;
	}
	return c == 0 ? s : NULL;
}

static inline const char *ta_strrchr(const char *s, int c)
{
	const char *last = NULL;
	for (; *s; s++) {
		if ((unsigned char)*s == (unsigned char)c)
			last = s;
	}
	return c == 0 ? s : last;
}

static inline size_t ta_strlcpy(char *dst, const char *src, size_t cap)
{
	size_t len = ta_strlen(src);
	if (cap > 0) {
		size_t copy = len < cap - 1 ? len : cap - 1;
		memcpy(dst, src, copy);
		dst[copy] = '\0';
	}
	return len;
}

static inline int ta_atoi(const char *s)
{
	int neg = 0;
	int val = 0;
	if (!s)
		return 0;
	while (*s == ' ' || *s == '\t')
		s++;
	if (*s == '-') {
		neg = 1;
		s++;
	} else if (*s == '+') {
		s++;
	}
	while (*s >= '0' && *s <= '9') {
		val = val * 10 + (*s - '0');
		s++;
	}
	return neg ? -val : val;
}

static inline size_t ta_u32_to_str(uint32_t v, char *buf)
{
	char tmp[16];
	size_t n = 0;
	if (v == 0) {
		buf[0] = '0';
		buf[1] = '\0';
		return 1;
	}
	while (v > 0) {
		tmp[n++] = (char)('0' + (v % 10));
		v /= 10;
	}
	for (size_t i = 0; i < n; i++)
		buf[i] = tmp[n - 1 - i];
	buf[n] = '\0';
	return n;
}

static inline const char *ta_getenv(const char *name)
{
	size_t nlen = ta_strlen(name);
	if (!ta_environ)
		return NULL;
	for (char **e = ta_environ; *e; e++) {
		if (ta_strncmp(*e, name, nlen) == 0 && (*e)[nlen] == '=')
			return *e + nlen + 1;
	}
	return NULL;
}

static inline uint16_t ta_htons(uint16_t v)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	return (uint16_t)((v >> 8) | (v << 8));
#else
	return v;
#endif
}

#ifdef TINYADBD_NOLIBC

static inline int ta_errno(void) { return ta_last_errno; }

int ta_open(const char *path, int flags, mode_t mode);
int ta_close(int fd);
ssize_t ta_read(int fd, void *buf, size_t len);
ssize_t ta_write(int fd, const void *buf, size_t len);
int ta_poll(struct pollfd *fds, size_t nfds, int timeout_ms);
int ta_pipe(int fds[2]);
#ifdef TINYADBD_USB_AIO
int ta_io_setup(unsigned depth, aio_context_t *ctx);
int ta_io_submit(aio_context_t ctx, struct iocb *cb);
int ta_io_wait(aio_context_t ctx, struct io_event *event);
void ta_io_destroy(aio_context_t ctx);
#endif
int ta_dup2(int oldfd, int newfd);
int ta_ioctl(int fd, unsigned long req, void *arg);
int ta_set_nonblock(int fd);
pid_t ta_fork(void);
int ta_execve(const char *path, char *const argv[], char *const envp[]);
pid_t ta_waitpid(pid_t pid, int *status, int options);
int ta_pidfd_open(pid_t pid);
int ta_kill(pid_t pid, int sig);
int ta_setsid(void);
void __attribute__((noreturn)) ta_exit(int code);
void ta_sleep_ms(int ms);
int ta_mkdir(const char *path, mode_t mode);
int ta_unlink(const char *path);
int ta_fchmod(int fd, mode_t mode);
int ta_utime_sec(const char *path, int64_t mtime_sec);
int ta_symlink(const char *target, const char *linkpath);
int ta_stat(const char *path, struct ta_stat *out, bool follow_links);
/* A NULL path requests metadata for the open descriptor itself. */
int ta_stat_at(int dirfd, const char *path, struct ta_stat *out, bool follow_links);
int ta_list_dir(const char *path, ta_dirent_cb cb, void *ctx);
#ifdef TINYADBD_TCP
int ta_tcp_listen(uint16_t port);
int ta_accept(int lfd);
void ta_tcp_set_nodelay(int fd);
#endif
void ta_ignore_sigpipe(void);
void ta_reboot(const char *arg);
void *ta_alloc(size_t sz);
void ta_free(void *ptr, size_t sz);

#else /* glibc / standard libc inline wrappers */

static inline int ta_errno(void) { return errno; }
static inline int ta_open(const char *path, int flags, mode_t mode) { return open(path, flags, mode); }
static inline int ta_close(int fd) { return close(fd); }
static inline ssize_t ta_read(int fd, void *buf, size_t len) { return read(fd, buf, len); }
static inline ssize_t ta_write(int fd, const void *buf, size_t len) { return write(fd, buf, len); }
static inline int ta_poll(struct pollfd *fds, size_t nfds, int timeout_ms) { return poll(fds, (nfds_t)nfds, timeout_ms); }
#ifdef TINYADBD_USB_AIO
static inline int ta_io_setup(unsigned depth, aio_context_t *ctx)
{
	return syscall(__NR_io_setup, depth, ctx);
}
static inline int ta_io_submit(aio_context_t ctx, struct iocb *cb)
{
	return syscall(__NR_io_submit, ctx, 1L, &cb);
}
static inline int ta_io_wait(aio_context_t ctx, struct io_event *event)
{
	return syscall(__NR_io_getevents, ctx, 1L, 1L, event, NULL);
}
static inline void ta_io_destroy(aio_context_t ctx)
{
	(void)syscall(__NR_io_destroy, ctx);
}
#endif
static inline int ta_pipe(int fds[2]) { return pipe2(fds, O_CLOEXEC); }
static inline int ta_dup2(int oldfd, int newfd) { return dup2(oldfd, newfd); }
static inline int ta_ioctl(int fd, unsigned long req, void *arg) { return ioctl(fd, req, arg); }
static inline int ta_set_nonblock(int fd)
{
	int fl = fcntl(fd, F_GETFL, 0);
	return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}
static inline pid_t ta_fork(void) { return fork(); }
static inline int ta_execve(const char *path, char *const argv[], char *const envp[]) { return execve(path, argv, envp); }
static inline pid_t ta_waitpid(pid_t pid, int *status, int options) { return waitpid(pid, status, options); }
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
static inline int ta_pidfd_open(pid_t pid) { return (int)syscall(SYS_pidfd_open, pid, 0U); }
static inline int ta_kill(pid_t pid, int sig) { return kill(pid, sig); }
static inline int ta_setsid(void) { return setsid(); }
static inline void __attribute__((noreturn)) ta_exit(int code) { _exit(code); }
static inline void ta_sleep_ms(int ms) { (void)poll(NULL, 0, ms); }
static inline int ta_mkdir(const char *path, mode_t mode) { return mkdir(path, mode); }
static inline int ta_unlink(const char *path) { return unlink(path); }
static inline int ta_fchmod(int fd, mode_t mode) { return fchmod(fd, mode); }
static inline int ta_utime_sec(const char *path, int64_t mtime_sec)
{
	struct timespec ts[2];
	ts[0].tv_sec = (time_t)mtime_sec;
	ts[0].tv_nsec = 0;
	ts[1].tv_sec = (time_t)mtime_sec;
	ts[1].tv_nsec = 0;
	return utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW);
}
static inline int ta_symlink(const char *target, const char *linkpath) { return symlink(target, linkpath); }

static inline int ta_stat_at(int dirfd, const char *path, struct ta_stat *out, bool follow_links)
{
	struct stat st;
	int r = path ? fstatat(dirfd, path, &st, follow_links ? 0 : AT_SYMLINK_NOFOLLOW)
		     : fstat(dirfd, &st);
	if (r < 0)
		return -1;
	out->dev = (uint64_t)st.st_dev;
	out->ino = (uint64_t)st.st_ino;
	out->mode = (uint32_t)st.st_mode;
	out->nlink = (uint32_t)st.st_nlink;
	out->uid = (uint32_t)st.st_uid;
	out->gid = (uint32_t)st.st_gid;
	out->size = (uint64_t)st.st_size;
	out->atime = (int64_t)st.st_atime;
	out->mtime = (int64_t)st.st_mtime;
	out->ctime = (int64_t)st.st_ctime;
	return 0;
}

static inline int ta_stat(const char *path, struct ta_stat *out, bool follow_links)
{
	return ta_stat_at(AT_FDCWD, path, out, follow_links);
}

static inline int ta_list_dir(const char *path, ta_dirent_cb cb, void *ctx)
{
	DIR *d = opendir(path);
	if (!d)
		return -1;
	int dfd = dirfd(d);
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (cb(dfd, de->d_name, ctx) < 0) {
			closedir(d);
			return -1;
		}
	}
	closedir(d);
	return 0;
}

#ifdef TINYADBD_TCP
static inline int ta_tcp_listen(uint16_t port)
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	int one = 1;
	(void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = ta_htons(port);
	addr.sin_addr.s_addr = 0;
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
	    listen(fd, 4) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static inline int ta_accept(int lfd)
{
	return accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
}

static inline void ta_tcp_set_nodelay(int fd)
{
	int one = 1;
	(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}
#endif

static inline void ta_ignore_sigpipe(void)
{
	signal(SIGPIPE, SIG_IGN);
}

static inline void ta_reboot(const char *arg)
{
	sync();
	if (arg && *arg) {
		syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
			LINUX_REBOOT_CMD_RESTART2, arg);
	} else {
		reboot(RB_AUTOBOOT);
	}
}

static inline void *ta_alloc(size_t sz)
{
	void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE,
		       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

static inline void ta_free(void *ptr, size_t sz)
{
	if (ptr)
		munmap(ptr, sz);
}

#endif /* TINYADBD_NOLIBC */

/* Common exact I/O helpers */
static inline int ta_read_all(int fd, void *buf, size_t len)
{
	uint8_t *p = (uint8_t *)buf;
	while (len > 0) {
		ssize_t n = ta_read(fd, p, len);
		if (n < 0) {
			if (ta_errno() == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		p += (size_t)n;
		len -= (size_t)n;
	}
	return 0;
}

static inline int ta_write_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	while (len > 0) {
		ssize_t n = ta_write(fd, p, len);
		if (n < 0) {
			if (ta_errno() == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		p += (size_t)n;
		len -= (size_t)n;
	}
	return 0;
}

#endif /* TINYADBD_COMPAT_H */
