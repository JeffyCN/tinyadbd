#include "adb_proto.h"

#ifndef TIOCGPTN
#define TIOCGPTN 0x80045430UL
#endif
#ifndef TIOCSPTLCK
#define TIOCSPTLCK 0x40045431UL
#endif
#ifndef TIOCSCTTY
#define TIOCSCTTY 0x540EUL
#endif
#ifndef TIOCSWINSZ
#define TIOCSWINSZ 0x5414UL
#endif

static int parse_winsize(const char *s, size_t len, struct ta_winsize *ws)
{
	/* Format: "<rows>x<cols>,<xpixels>x<ypixels>" */
	char buf[64];
	if (len >= sizeof(buf))
		len = sizeof(buf) - 1;
	memcpy(buf, s, len);
	buf[len] = '\0';

	uint32_t vals[4] = {0, 0, 0, 0};
	const char *p = buf;
	for (int i = 0; i < 4; i++) {
		if (*p < '0' || *p > '9')
			return -1;
		uint32_t v = 0;
		while (*p >= '0' && *p <= '9') {
			v = v * 10 + (uint32_t)(*p - '0');
			p++;
		}
		vals[i] = v;
		if (i == 0 || i == 2) {
			if (*p != 'x')
				return -1;
			p++;
		} else if (i == 1) {
			if (*p != ',')
				return -1;
			p++;
		}
	}
	ws->ws_row = (uint16_t)vals[0];
	ws->ws_col = (uint16_t)vals[1];
	ws->ws_xpixel = (uint16_t)vals[2];
	ws->ws_ypixel = (uint16_t)vals[3];
	return 0;
}

static int open_pty_master(char *pts_path, size_t cap)
{
	int mfd = ta_open("/dev/ptmx", O_RDWR | O_NOCTTY | O_CLOEXEC, 0);
	if (mfd < 0)
		return -1;
	int unlock = 0;
	if (ta_ioctl(mfd, TIOCSPTLCK, &unlock) < 0) {
		ta_close(mfd);
		return -1;
	}
	uint32_t ptn = 0;
	if (ta_ioctl(mfd, TIOCGPTN, &ptn) < 0) {
		ta_close(mfd);
		return -1;
	}
	char num[16];
	size_t nlen = ta_u32_to_str(ptn, num);
	static const char pfx[] = "/dev/pts/";
	if (sizeof(pfx) - 1 + nlen + 1 > cap) {
		ta_close(mfd);
		return -1;
	}
	memcpy(pts_path, pfx, sizeof(pfx) - 1);
	memcpy(pts_path + sizeof(pfx) - 1, num, nlen + 1);
	return mfd;
}

static int send_shell_v2(struct adb_daemon *d, struct adb_stream *s,
			 uint8_t id, const void *data, size_t len)
{
	uint8_t pkt[5 + 32768];
	if (len > 32768)
		len = 32768;
	pkt[0] = id;
	uint32_t l32 = (uint32_t)len;
	memcpy(pkt + 1, &l32, 4);
	if (len > 0)
		memcpy(pkt + 5, data, len);
	return daemon_send_wrte(d, s, pkt, 5 + len) < 0 ? -1 : 0;
}

int svc_shell_open(struct adb_daemon *d, struct adb_stream *s, const char *dest)
{
	(void)d;
	struct shell_state *sh = &s->u.sh;
	memset(sh, 0, sizeof(*sh));
	sh->pid = -1;
	sh->pid_fd = -1;
	sh->exit_code = 255;
	sh->in_fd = -1;
	sh->out_fd = -1;
	sh->err_fd = -1;

	/* Parse "shell[,opts]:<cmd>" or "exec:<cmd>" */
	bool is_exec = (ta_strncmp(dest, "exec:", 5) == 0);
	const char *colon = ta_strchr(dest, ':');
	if (!colon)
		return -1;
	const char *cmd = colon + 1;
	bool has_cmd = (cmd[0] != '\0');
	if (is_exec && !has_cmd)
		return -1;
	/* Force PTY for password auth so interactive read prompts work */
	bool use_pty = !is_exec && !has_cmd;
	bool use_v2 = false;
	char term_env[80] = "TERM=dumb";

	if (!is_exec && dest[5] == ',') {
		const char *p = dest + 6;
		while (p < colon) {
			const char *comma = p;
			while (comma < colon && *comma != ',')
				comma++;
			size_t tlen = (size_t)(comma - p);
			if (tlen == 2 && ta_strncmp(p, "v2", 2) == 0) {
				use_v2 = true;
			} else if (tlen == 3 && ta_strncmp(p, "pty", 3) == 0) {
				use_pty = true;
			} else if (tlen == 3 && ta_strncmp(p, "raw", 3) == 0) {
				use_pty = false;
			} else if (tlen > 5 && ta_strncmp(p, "TERM=", 5) == 0) {
				size_t copy = tlen < sizeof(term_env) - 1 ? tlen : sizeof(term_env) - 1;
				memcpy(term_env, p, copy);
				term_env[copy] = '\0';
			}
			p = comma < colon ? comma + 1 : colon;
		}
	}

	const char *shell = ta_getenv("ADBD_SHELL");
	if (!shell || !shell[0])
		shell = "/bin/sh";

	int in_p[2] = {-1, -1};
	int out_p[2] = {-1, -1};
	int err_p[2] = {-1, -1};
	int pty_master = -1;
	char pts_path[32];

	if (use_pty) {
		pty_master = open_pty_master(pts_path, sizeof(pts_path));
		if (pty_master < 0)
			use_pty = false; /* Fallback to pipes if /dev/ptmx unavailable */
	}

	if (!use_pty) {
		if (ta_pipe(in_p) < 0 || ta_pipe(out_p) < 0) {
			if (in_p[0] >= 0) { ta_close(in_p[0]); ta_close(in_p[1]); }
			return -1;
		}
		if (use_v2 && ta_pipe(err_p) < 0) {
			ta_close(in_p[0]); ta_close(in_p[1]);
			ta_close(out_p[0]); ta_close(out_p[1]);
			return -1;
		}
	}

	pid_t pid = ta_fork();
	if (pid < 0) {
		if (pty_master >= 0) ta_close(pty_master);
		if (in_p[0] >= 0) { ta_close(in_p[0]); ta_close(in_p[1]); }
		if (out_p[0] >= 0) { ta_close(out_p[0]); ta_close(out_p[1]); }
		if (err_p[0] >= 0) { ta_close(err_p[0]); ta_close(err_p[1]); }
		return -1;
	}

	if (pid == 0) {
		ta_setsid();
		if (use_pty) {
			int slave = ta_open(pts_path, O_RDWR, 0);
			if (slave < 0)
				ta_exit(126);
			(void)ta_ioctl(slave, TIOCSCTTY, (void *)0);
			ta_dup2(slave, 0);
			ta_dup2(slave, 1);
			ta_dup2(slave, 2);
			if (slave > 2)
				ta_close(slave);
			ta_close(pty_master);
		} else {
			ta_dup2(in_p[0], 0);
			ta_dup2(out_p[1], 1);
			ta_dup2(use_v2 ? err_p[1] : out_p[1], 2);
			ta_close(in_p[0]); ta_close(in_p[1]);
			ta_close(out_p[0]); ta_close(out_p[1]);
			if (err_p[0] >= 0) { ta_close(err_p[0]); ta_close(err_p[1]); }
		}

		/* Build child envp, replacing or appending TERM */
		char *envp[128];
		size_t ei = 0;
		bool had_term = false;
		if (ta_environ) {
			for (char **e = ta_environ; *e && ei < 125; e++) {
				if (ta_strncmp(*e, "TERM=", 5) == 0) {
					envp[ei++] = term_env;
					had_term = true;
				} else {
					envp[ei++] = *e;
				}
			}
		}
		if (!had_term && ei < 126)
			envp[ei++] = term_env;
		envp[ei] = NULL;

		char *argv[4];
		argv[0] = (char *)shell;
		if (has_cmd) {
			argv[1] = (char *)"-c";
			argv[2] = (char *)cmd;
			argv[3] = NULL;
		} else {
			argv[1] = NULL;
		}
		ta_execve(shell, argv, envp);
		/* Fallback to /bin/sh if ADBD_SHELL failed */
		argv[0] = (char *)"/bin/sh";
		ta_execve("/bin/sh", argv, envp);
		ta_exit(127);
	}

	sh->pid = pid;
	sh->pid_fd = ta_pidfd_open(pid);
	sh->is_pty = use_pty;
	sh->v2 = use_v2;
	if (use_pty) {
		ta_set_nonblock(pty_master);
		sh->in_fd = pty_master;
		sh->out_fd = pty_master;
		sh->err_fd = -1;
	} else {
		ta_close(in_p[0]);
		ta_close(out_p[1]);
		if (err_p[1] >= 0)
			ta_close(err_p[1]);
		ta_set_nonblock(out_p[0]);
		if (err_p[0] >= 0)
			ta_set_nonblock(err_p[0]);
		sh->in_fd = in_p[1];
		sh->out_fd = out_p[0];
		sh->err_fd = err_p[0];
	}
	return 0;
}

static void handle_v2_ctrl(struct shell_state *sh)
{
	if (sh->cur_id == SHELL_ID_CLOSE_STDIN) {
		if (!sh->is_pty && sh->in_fd >= 0) {
			ta_close(sh->in_fd);
			sh->in_fd = -1;
		}
	} else if (sh->cur_id == SHELL_ID_WINSIZE && sh->is_pty && sh->in_fd >= 0) {
		struct ta_winsize ws;
		if (parse_winsize(sh->ctrl_buf, sh->ctrl_len, &ws) == 0)
			(void)ta_ioctl(sh->in_fd, TIOCSWINSZ, &ws);
	}
}

void svc_shell_on_wrte(struct adb_daemon *d, struct adb_stream *s,
		       const uint8_t *data, size_t len)
{
	(void)d;
	struct shell_state *sh = &s->u.sh;
	if (!sh->v2) {
		if (sh->in_fd >= 0 && len > 0)
			(void)ta_write_all(sh->in_fd, data, len);
		return;
	}

	size_t off = 0;
	while (off < len) {
		if (sh->cur_rem == 0) {
			size_t need = 5 - sh->hdr_have;
			size_t take = (len - off) < need ? (len - off) : need;
			memcpy(sh->hdr_buf + sh->hdr_have, data + off, take);
			sh->hdr_have += take;
			off += take;
			if (sh->hdr_have < 5)
				break;
			sh->cur_id = sh->hdr_buf[0];
			memcpy(&sh->cur_rem, sh->hdr_buf + 1, 4);
			sh->hdr_have = 0;
			sh->ctrl_len = 0;
			if (sh->cur_rem == 0) {
				handle_v2_ctrl(sh);
				continue;
			}
		}

		size_t chunk = (len - off) < sh->cur_rem ? (len - off) : sh->cur_rem;
		if (sh->cur_id == SHELL_ID_STDIN) {
			if (sh->in_fd >= 0 && chunk > 0)
				(void)ta_write_all(sh->in_fd, data + off, chunk);
		} else if (sh->cur_id == SHELL_ID_WINSIZE) {
			size_t space = sizeof(sh->ctrl_buf) - 1 - sh->ctrl_len;
			size_t copy = chunk < space ? chunk : space;
			if (copy > 0) {
				memcpy(sh->ctrl_buf + sh->ctrl_len, data + off, copy);
				sh->ctrl_len += copy;
			}
		}
		off += chunk;
		sh->cur_rem -= (uint32_t)chunk;
		if (sh->cur_rem == 0)
			handle_v2_ctrl(sh);
	}
}

void svc_shell_on_fd(struct adb_daemon *d, struct adb_stream *s, int fd, short revents)
{
	struct shell_state *sh = &s->u.sh;
	if (!(revents & (POLLIN | POLLHUP | POLLERR)))
		return;

	uint8_t buf[32768];
	size_t max_read = daemon_max_payload(d);
	if (sh->v2)
		max_read -= 5; /* shell_v2 sub-packet header */
	if (max_read > sizeof(buf))
		max_read = sizeof(buf);
	ssize_t n = ta_read(fd, buf, max_read);
	if (n > 0) {
		if (sh->v2) {
			uint8_t id = (fd == sh->err_fd) ? SHELL_ID_STDERR : SHELL_ID_STDOUT;
			(void)send_shell_v2(d, s, id, buf, (size_t)n);
		} else {
			(void)daemon_send_wrte(d, s, buf, (size_t)n);
		}
		return;
	}
	if (n < 0 && (ta_errno() == EAGAIN || ta_errno() == EINTR))
		return;

	/* EOF or EIO (normal PTY slave close on Linux) */
	if (fd == sh->out_fd) {
		if (sh->is_pty) {
			ta_close(sh->out_fd);
			sh->in_fd = -1;
			sh->out_fd = -1;
		} else {
			ta_close(sh->out_fd);
			sh->out_fd = -1;
		}
	} else if (fd == sh->err_fd) {
		ta_close(sh->err_fd);
		sh->err_fd = -1;
	}
	svc_shell_tick(d, s);
}

void svc_shell_tick(struct adb_daemon *d, struct adb_stream *s)
{
	struct shell_state *sh = &s->u.sh;
	if (sh->out_fd >= 0 || sh->err_fd >= 0)
		return;

	if (sh->pid > 0) {
		int status = 0;
		pid_t r = ta_waitpid(sh->pid, &status, WNOHANG);
		if (r == 0)
			return; /* Still running; pidfd/poll wakes us later */
		if (sh->pid_fd >= 0) {
			ta_close(sh->pid_fd);
			sh->pid_fd = -1;
		}
		sh->pid = -1;
		if (r > 0) {
			sh->reaped = true;
			if (WIFEXITED(status))
				sh->exit_code = (uint8_t)WEXITSTATUS(status);
			else if (WIFSIGNALED(status))
				sh->exit_code = (uint8_t)(128 + WTERMSIG(status));
		}
	}

	if (sh->v2 && !sh->exit_sent) {
		if (!s->remote_ready)
			return;
		sh->exit_sent = true;
		(void)send_shell_v2(d, s, SHELL_ID_EXIT, &sh->exit_code, 1);
		s->closing = true;
		return;
	}
#ifdef TINYADBD_AUTH_PASSWORD
	if (sh->is_auth && sh->reaped && sh->exit_code == 0)
		daemon_on_auth_passed(d);
#endif
	daemon_close_stream(d, s);
}

#ifdef TINYADBD_AUTH_PASSWORD
int svc_shell_open_auth(struct adb_daemon *d, struct adb_stream *s)
{
	const char *cmd = auth_password_cmd();
	char dest[512];
	static const char pfx[] = "shell,pty:";
	size_t clen = ta_strlen(cmd);
	if (sizeof(pfx) - 1 + clen + 1 > sizeof(dest))
		return -1;
	memcpy(dest, pfx, sizeof(pfx) - 1);
	memcpy(dest + sizeof(pfx) - 1, cmd, clen + 1);
	if (svc_shell_open(d, s, dest) < 0)
		return -1;
	s->u.sh.is_auth = true;
	return 0;
}
#endif

void svc_shell_close(struct adb_stream *s)
{
	struct shell_state *sh = &s->u.sh;
	if (sh->is_pty) {
		if (sh->out_fd >= 0)
			ta_close(sh->out_fd);
	} else {
		if (sh->in_fd >= 0)
			ta_close(sh->in_fd);
		if (sh->out_fd >= 0)
			ta_close(sh->out_fd);
		if (sh->err_fd >= 0)
			ta_close(sh->err_fd);
	}
	sh->in_fd = sh->out_fd = sh->err_fd = -1;
	if (sh->pid_fd >= 0) {
		ta_close(sh->pid_fd);
		sh->pid_fd = -1;
	}
	if (sh->pid > 0) {
		ta_kill(sh->pid, SIGHUP);
		ta_kill(sh->pid, SIGTERM);
		int status = 0;
		for (int i = 0; i < 10; i++) {
			if (ta_waitpid(sh->pid, &status, WNOHANG) > 0) {
				sh->pid = -1;
				break;
			}
			ta_sleep_ms(10);
		}
		if (sh->pid > 0) {
			ta_kill(sh->pid, SIGKILL);
			ta_waitpid(sh->pid, &status, 0);
			sh->pid = -1;
		}
	}
}
