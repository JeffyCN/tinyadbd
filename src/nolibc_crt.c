#ifdef TINYADBD_NOLIBC

#include "compat.h"
#include <asm/unistd.h>

char **ta_environ;
int ta_last_errno;

extern int main(int argc, char **argv);

/* Architecture-specific raw Linux syscall primitives */
#if defined(__aarch64__)

static inline long ta_syscall6(long nr, long a0, long a1, long a2,
			       long a3, long a4, long a5)
{
	register long x8 __asm__("x8") = nr;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;
	register long x3 __asm__("x3") = a3;
	register long x4 __asm__("x4") = a4;
	register long x5 __asm__("x5") = a5;
	__asm__ volatile("svc #0"
			 : "+r"(x0)
			 : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
			 : "memory", "cc");
	return x0;
}

__asm__(
	".text\n"
	".globl _start\n"
	"_start:\n"
	"  mov x0, sp\n"
	"  and sp, x0, #-16\n"
	"  bl _start_c\n"
);

#elif defined(__riscv) && (__riscv_xlen == 64)

static inline long ta_syscall6(long nr, long a0, long a1, long a2,
			       long a3, long a4, long a5)
{
	register long _a7 __asm__("a7") = nr;
	register long _a0 __asm__("a0") = a0;
	register long _a1 __asm__("a1") = a1;
	register long _a2 __asm__("a2") = a2;
	register long _a3 __asm__("a3") = a3;
	register long _a4 __asm__("a4") = a4;
	register long _a5 __asm__("a5") = a5;
	__asm__ volatile("ecall"
			 : "+r"(_a0)
			 : "r"(_a7), "r"(_a1), "r"(_a2), "r"(_a3), "r"(_a4), "r"(_a5)
			 : "memory");
	return _a0;
}

__asm__(
	".text\n"
	".globl _start\n"
	"_start:\n"
	"  mv a0, sp\n"
	"  andi sp, sp, -16\n"
	"  call _start_c\n"
);

#elif defined(__arm__)

static inline long ta_syscall6(long nr, long a0, long a1, long a2,
			       long a3, long a4, long a5)
{
	register long _r7 __asm__("r7") = nr;
	register long _r0 __asm__("r0") = a0;
	register long _r1 __asm__("r1") = a1;
	register long _r2 __asm__("r2") = a2;
	register long _r3 __asm__("r3") = a3;
	register long _r4 __asm__("r4") = a4;
	register long _r5 __asm__("r5") = a5;
	__asm__ volatile("svc #0"
			 : "+r"(_r0)
			 : "r"(_r7), "r"(_r1), "r"(_r2), "r"(_r3), "r"(_r4), "r"(_r5)
			 : "memory", "cc");
	return _r0;
}

__asm__(
	".text\n"
	".globl _start\n"
	"_start:\n"
	"  mov r0, sp\n"
	"  bic sp, r0, #7\n"
	"  bl _start_c\n"
);

#elif defined(__x86_64__)

static inline long ta_syscall6(long nr, long a0, long a1, long a2,
			       long a3, long a4, long a5)
{
	long ret;
	register long r10 __asm__("r10") = a3;
	register long r8 __asm__("r8") = a4;
	register long r9 __asm__("r9") = a5;
	__asm__ volatile("syscall"
			 : "=a"(ret)
			 : "a"(nr), "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
			 : "rcx", "r11", "memory");
	return ret;
}

__asm__(
	".text\n"
	".globl _start\n"
	"_start:\n"
	"  mov %rsp, %rdi\n"
	"  and $-16, %rsp\n"
	"  call _start_c\n"
);

#else
#error "Unsupported architecture for TINYADBD_NOLIBC"
#endif

static inline long sys_ret(long r)
{
	if ((unsigned long)r >= (unsigned long)-4095L) {
		ta_last_errno = (int)(-r);
		return -1;
	}
	return r;
}

void __attribute__((noreturn, used)) _start_c(long *sp)
{
	int argc = (int)sp[0];
	char **argv = (char **)(sp + 1);
	ta_environ = argv + argc + 1;
	ta_exit(main(argc, argv));
}

/* Freestanding memory routines (also called by GCC codegen) */
void * __attribute__((used)) memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0; i < n; i++)
		d[i] = s[i];
	return dst;
}

void * __attribute__((used)) memmove(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	if (d < s) {
		for (size_t i = 0; i < n; i++)
			d[i] = s[i];
	} else if (d > s) {
		for (size_t i = n; i > 0; i--)
			d[i - 1] = s[i - 1];
	}
	return dst;
}

void * __attribute__((used)) memset(void *dst, int c, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	for (size_t i = 0; i < n; i++)
		d[i] = (uint8_t)c;
	return dst;
}

int __attribute__((used)) memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *pa = (const uint8_t *)a;
	const uint8_t *pb = (const uint8_t *)b;
	for (size_t i = 0; i < n; i++) {
		if (pa[i] != pb[i])
			return (int)pa[i] - (int)pb[i];
	}
	return 0;
}

int ta_open(const char *path, int flags, mode_t mode)
{
	return (int)sys_ret(ta_syscall6(__NR_openat, AT_FDCWD, (long)path, flags, mode, 0, 0));
}

int ta_close(int fd)
{
	return (int)sys_ret(ta_syscall6(__NR_close, fd, 0, 0, 0, 0, 0));
}

ssize_t ta_read(int fd, void *buf, size_t len)
{
	return (ssize_t)sys_ret(ta_syscall6(__NR_read, fd, (long)buf, (long)len, 0, 0, 0));
}

ssize_t ta_write(int fd, const void *buf, size_t len)
{
	return (ssize_t)sys_ret(ta_syscall6(__NR_write, fd, (long)buf, (long)len, 0, 0, 0));
}

int ta_poll(struct pollfd *fds, size_t nfds, int timeout_ms)
{
#ifdef __NR_poll
	return (int)sys_ret(ta_syscall6(__NR_poll, (long)fds, (long)nfds, timeout_ms, 0, 0, 0));
#else
	struct {
		int64_t tv_sec;
		int64_t tv_nsec;
	} ts;
	void *tsp = NULL;
	if (timeout_ms >= 0) {
		ts.tv_sec = timeout_ms / 1000;
		ts.tv_nsec = (int64_t)(timeout_ms % 1000) * 1000000L;
		tsp = &ts;
	}
	return (int)sys_ret(ta_syscall6(__NR_ppoll, (long)fds, (long)nfds, (long)tsp, 0, 8, 0));
#endif
}

#ifdef TINYADBD_USB_AIO
int ta_io_setup(unsigned depth, aio_context_t *ctx)
{
	return (int)sys_ret(ta_syscall6(__NR_io_setup, depth, (long)ctx, 0, 0, 0, 0));
}

int ta_io_submit(aio_context_t ctx, struct iocb *cb)
{
	return (int)sys_ret(ta_syscall6(__NR_io_submit, ctx, 1, (long)&cb, 0, 0, 0));
}

int ta_io_wait(aio_context_t ctx, struct io_event *event)
{
	return (int)sys_ret(ta_syscall6(__NR_io_getevents, ctx, 1, 1, (long)event, 0, 0));
}

void ta_io_destroy(aio_context_t ctx)
{
	(void)ta_syscall6(__NR_io_destroy, ctx, 0, 0, 0, 0, 0);
}
#endif

int ta_pipe(int fds[2])
{
	return (int)sys_ret(ta_syscall6(__NR_pipe2, (long)fds, O_CLOEXEC, 0, 0, 0, 0));
}

int ta_dup2(int oldfd, int newfd)
{
	if (oldfd == newfd)
		return newfd;
	return (int)sys_ret(ta_syscall6(__NR_dup3, oldfd, newfd, 0, 0, 0, 0));
}

int ta_ioctl(int fd, unsigned long req, void *arg)
{
	return (int)sys_ret(ta_syscall6(__NR_ioctl, fd, (long)req, (long)arg, 0, 0, 0));
}

int ta_set_nonblock(int fd)
{
	long fl = sys_ret(ta_syscall6(__NR_fcntl, fd, F_GETFL, 0, 0, 0, 0));
	if (fl < 0)
		return -1;
	return (int)sys_ret(ta_syscall6(__NR_fcntl, fd, F_SETFL, fl | O_NONBLOCK, 0, 0, 0));
}

pid_t ta_fork(void)
{
	return (pid_t)sys_ret(ta_syscall6(__NR_clone, SIGCHLD, 0, 0, 0, 0, 0));
}

int ta_execve(const char *path, char *const argv[], char *const envp[])
{
	return (int)sys_ret(ta_syscall6(__NR_execve, (long)path, (long)argv, (long)envp, 0, 0, 0));
}

pid_t ta_waitpid(pid_t pid, int *status, int options)
{
	return (pid_t)sys_ret(ta_syscall6(__NR_wait4, pid, (long)status, options, 0, 0, 0));
}

#ifndef __NR_pidfd_open
#define __NR_pidfd_open 434
#endif

int ta_pidfd_open(pid_t pid)
{
	return (int)sys_ret(ta_syscall6(__NR_pidfd_open, pid, 0, 0, 0, 0, 0));
}

int ta_kill(pid_t pid, int sig)
{
	return (int)sys_ret(ta_syscall6(__NR_kill, pid, sig, 0, 0, 0, 0));
}

int ta_setsid(void)
{
	return (int)sys_ret(ta_syscall6(__NR_setsid, 0, 0, 0, 0, 0, 0));
}

void __attribute__((noreturn)) ta_exit(int code)
{
	ta_syscall6(__NR_exit_group, code, 0, 0, 0, 0, 0);
	for (;;)
		;
}

void ta_sleep_ms(int ms)
{
	(void)ta_poll(NULL, 0, ms);
}

int ta_mkdir(const char *path, mode_t mode)
{
	return (int)sys_ret(ta_syscall6(__NR_mkdirat, AT_FDCWD, (long)path, mode, 0, 0, 0));
}

int ta_unlink(const char *path)
{
	return (int)sys_ret(ta_syscall6(__NR_unlinkat, AT_FDCWD, (long)path, 0, 0, 0, 0));
}

int ta_fchmod(int fd, mode_t mode)
{
	return (int)sys_ret(ta_syscall6(__NR_fchmod, fd, mode, 0, 0, 0, 0));
}

int ta_utime_sec(const char *path, int64_t mtime_sec)
{
#ifdef __NR_utimensat_time64
	struct {
		int64_t tv_sec;
		int64_t tv_nsec;
	} ts64[2];
	ts64[0].tv_sec = mtime_sec;
	ts64[0].tv_nsec = 0;
	ts64[1].tv_sec = mtime_sec;
	ts64[1].tv_nsec = 0;
	long r = ta_syscall6(__NR_utimensat_time64, AT_FDCWD, (long)path,
			     (long)ts64, AT_SYMLINK_NOFOLLOW, 0, 0);
	if (r != -ENOSYS)
		return (int)sys_ret(r);
#endif
	struct {
		long tv_sec;
		long tv_nsec;
	} ts[2];
	ts[0].tv_sec = (long)mtime_sec;
	ts[0].tv_nsec = 0;
	ts[1].tv_sec = (long)mtime_sec;
	ts[1].tv_nsec = 0;
	return (int)sys_ret(ta_syscall6(__NR_utimensat, AT_FDCWD, (long)path,
					(long)ts, AT_SYMLINK_NOFOLLOW, 0, 0));
}

int ta_symlink(const char *target, const char *linkpath)
{
	return (int)sys_ret(ta_syscall6(__NR_symlinkat, (long)target, AT_FDCWD, (long)linkpath, 0, 0, 0));
}

int ta_stat_at(int dirfd, const char *path, struct ta_stat *out, bool follow_links)
{
	struct statx stx;
	int flags = follow_links ? 0 : AT_SYMLINK_NOFOLLOW;
	if (!path) {
		flags = AT_EMPTY_PATH;
		path = "";
	}
	memset(&stx, 0, sizeof(stx));
	if (sys_ret(ta_syscall6(__NR_statx, dirfd, (long)path, flags,
				STATX_BASIC_STATS, (long)&stx, 0)) < 0)
		return -1;
	out->dev = ta_makedev(stx.stx_dev_major, stx.stx_dev_minor);
	out->ino = stx.stx_ino;
	out->mode = stx.stx_mode;
	out->nlink = stx.stx_nlink;
	out->uid = stx.stx_uid;
	out->gid = stx.stx_gid;
	out->size = stx.stx_size;
	out->atime = stx.stx_atime.tv_sec;
	out->mtime = stx.stx_mtime.tv_sec;
	out->ctime = stx.stx_ctime.tv_sec;
	return 0;
}

int ta_stat(const char *path, struct ta_stat *out, bool follow_links)
{
	return ta_stat_at(AT_FDCWD, path, out, follow_links);
}

struct linux_dirent64 {
	uint64_t d_ino;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	char d_name[];
};

int ta_list_dir(const char *path, ta_dirent_cb cb, void *ctx)
{
	int fd = ta_open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	uint8_t buf[4096];
	for (;;) {
		long n = sys_ret(ta_syscall6(__NR_getdents64, fd, (long)buf, sizeof(buf), 0, 0, 0));
		if (n < 0) {
			ta_close(fd);
			return -1;
		}
		if (n == 0)
			break;
		long pos = 0;
		while (pos < n) {
			struct linux_dirent64 *de = (struct linux_dirent64 *)(buf + pos);
			if (cb(fd, de->d_name, ctx) < 0) {
				ta_close(fd);
				return -1;
			}
			pos += de->d_reclen;
		}
	}
	ta_close(fd);
	return 0;
}

#ifdef TINYADBD_TCP
struct ta_sockaddr_in {
	uint16_t sin_family;
	uint16_t sin_port;
	uint32_t sin_addr;
	uint8_t sin_zero[8];
};

#define TA_AF_INET      2
#define TA_SOCK_STREAM  1
#define TA_SOCK_CLOEXEC 02000000
#define TA_SOL_SOCKET   1
#define TA_SO_REUSEADDR 2
#define TA_IPPROTO_TCP  6
#define TA_TCP_NODELAY  1

int ta_tcp_listen(uint16_t port)
{
	int fd = (int)sys_ret(ta_syscall6(__NR_socket, TA_AF_INET,
					  TA_SOCK_STREAM | TA_SOCK_CLOEXEC, 0, 0, 0, 0));
	if (fd < 0)
		return -1;
	int one = 1;
	(void)ta_syscall6(__NR_setsockopt, fd, TA_SOL_SOCKET, TA_SO_REUSEADDR,
			  (long)&one, sizeof(one), 0);
	struct ta_sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = TA_AF_INET;
	addr.sin_port = ta_htons(port);
	addr.sin_addr = 0;
	if (sys_ret(ta_syscall6(__NR_bind, fd, (long)&addr, sizeof(addr), 0, 0, 0)) < 0 ||
	    sys_ret(ta_syscall6(__NR_listen, fd, 4, 0, 0, 0, 0)) < 0) {
		ta_close(fd);
		return -1;
	}
	return fd;
}

int ta_accept(int lfd)
{
	return (int)sys_ret(ta_syscall6(__NR_accept4, lfd, 0, 0, TA_SOCK_CLOEXEC, 0, 0));
}

void ta_tcp_set_nodelay(int fd)
{
	int one = 1;
	(void)ta_syscall6(__NR_setsockopt, fd, TA_IPPROTO_TCP, TA_TCP_NODELAY,
			  (long)&one, sizeof(one), 0);
}
#endif

void ta_ignore_sigpipe(void)
{
	/* Kernel rt_sigaction struct starts with handler pointer on all archs */
	unsigned long sa[8];
	memset(sa, 0, sizeof(sa));
	sa[0] = (unsigned long)1; /* SIG_IGN */
	(void)ta_syscall6(__NR_rt_sigaction, SIGPIPE, (long)sa, 0, 8, 0, 0);
}

void ta_reboot(const char *arg)
{
	(void)ta_syscall6(__NR_sync, 0, 0, 0, 0, 0, 0);
	if (arg && *arg) {
		(void)ta_syscall6(__NR_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
				  LINUX_REBOOT_CMD_RESTART2, (long)arg, 0, 0);
	} else {
		(void)ta_syscall6(__NR_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
				  LINUX_REBOOT_CMD_RESTART, 0, 0, 0);
	}
}

void *ta_alloc(size_t sz)
{
#ifdef __NR_mmap2
	long r = sys_ret(ta_syscall6(__NR_mmap2, 0, (long)sz,
				     PROT_READ | PROT_WRITE,
				     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
#else
	long r = sys_ret(ta_syscall6(__NR_mmap, 0, (long)sz,
				     PROT_READ | PROT_WRITE,
				     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
#endif
	/* mmap failure is exactly -1 after sys_ret(); a plain r < 0 test
	 * misclassifies valid high addresses as errors on 32-bit 3G/1G. */
	return r == -1 ? NULL : (void *)r;
}

void ta_free(void *ptr, size_t sz)
{
	if (ptr)
		(void)ta_syscall6(__NR_munmap, (long)ptr, (long)sz, 0, 0, 0, 0);
}

#endif /* TINYADBD_NOLIBC */
