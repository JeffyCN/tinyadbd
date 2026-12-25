#include "adb_proto.h"
#include "transport.h"

struct adb_daemon {
	struct adb_transport tr;
	uint32_t peer_version;
	uint32_t max_payload;
	uint32_t next_local_id;
	bool conn_dead;
#if defined(TINYADBD_AUTH_PASSWORD) || defined(TINYADBD_AUTH_RSA)
	bool auth_required;
	bool authed;
	uint32_t failed_auth_attempts;
#endif
#ifdef TINYADBD_AUTH_RSA
	uint8_t auth_token[ADB_AUTH_TOKEN_SIZE];
#endif
	struct adb_stream streams[MAX_STREAMS];
	uint8_t *rx_buf;
};

static uint32_t adb_checksum(const uint8_t *data, size_t len)
{
	uint32_t sum = 0;
	for (size_t i = 0; i < len; i++)
		sum += data[i];
	return sum;
}

static int daemon_send_pkt(struct adb_daemon *d, uint32_t cmd,
			   uint32_t arg0, uint32_t arg1,
			   const void *data, size_t len)
{
	struct adb_msg hdr;
	hdr.command = cmd;
	hdr.arg0 = arg0;
	hdr.arg1 = arg1;
	hdr.data_length = (uint32_t)len;
	hdr.data_check = (d->peer_version < A_VERSION_SKIP_CHECKSUM && len > 0)
				 ? adb_checksum((const uint8_t *)data, len)
				 : 0;
	hdr.magic = cmd ^ 0xffffffffU;
	if (transport_write_pkt(&d->tr, &hdr, data) < 0) {
		d->conn_dead = true;
		return -1;
	}
	return 0;
}

bool daemon_is_usb(const struct adb_daemon *d)
{
	return d->tr.is_usb;
}

static uint32_t payload_limit(const struct adb_daemon *d)
{
	return d->tr.is_usb ? MAX_PAYLOAD : TCP_MAX_PAYLOAD;
}

uint32_t daemon_max_payload(const struct adb_daemon *d)
{
	return d->max_payload;
}

ssize_t daemon_send_wrte(struct adb_daemon *d, struct adb_stream *s,
			 const void *data, size_t len)
{
	if (s->kind == STREAM_NONE || d->conn_dead)
		return -1;
	if (len > d->max_payload)
		len = d->max_payload;
	s->remote_ready = false;
	if (daemon_send_pkt(d, A_WRTE, s->local_id, s->remote_id, data, len) < 0)
		return -1;
	return (ssize_t)len;
}

static void stream_release(struct adb_stream *s)
{
	if (s->kind == STREAM_SHELL)
		svc_shell_close(s);
	else if (s->kind == STREAM_SYNC)
		svc_sync_close(s);
	s->kind = STREAM_NONE;
	s->local_id = 0;
	s->remote_id = 0;
	s->remote_ready = false;
	s->closing = false;
}

void daemon_close_stream(struct adb_daemon *d, struct adb_stream *s)
{
	if (s->kind == STREAM_NONE)
		return;
	uint32_t lid = s->local_id;
	uint32_t rid = s->remote_id;
	stream_release(s);
	if (!d->conn_dead)
		(void)daemon_send_pkt(d, A_CLSE, lid, rid, NULL, 0);
}

static void close_all_streams(struct adb_daemon *d)
{
	for (int i = 0; i < MAX_STREAMS; i++) {
		if (d->streams[i].kind != STREAM_NONE)
			stream_release(&d->streams[i]);
	}
}

static struct adb_stream *find_stream(struct adb_daemon *d, uint32_t local_id)
{
	if (local_id == 0)
		return NULL;
	for (int i = 0; i < MAX_STREAMS; i++) {
		if (d->streams[i].kind != STREAM_NONE && d->streams[i].local_id == local_id)
			return &d->streams[i];
	}
	return NULL;
}

static uint32_t alloc_local_id(struct adb_daemon *d)
{
	uint32_t id;
	do {
		id = ++d->next_local_id;
		if (id == 0)
			id = ++d->next_local_id;
	} while (find_stream(d, id) != NULL);
	return id;
}

static struct adb_stream *alloc_stream(struct adb_daemon *d, uint32_t remote_id)
{
	for (int i = 0; i < MAX_STREAMS; i++) {
		if (d->streams[i].kind == STREAM_NONE) {
			struct adb_stream *s = &d->streams[i];
			memset(s, 0, sizeof(*s));
			s->local_id = alloc_local_id(d);
			s->remote_id = remote_id;
			s->remote_ready = true;
			return s;
		}
	}
	return NULL;
}

static void daemon_send_connect(struct adb_daemon *d, bool with_shell_v2)
{
	static const char banner_full[] = "device::features=shell_v2,stat_v2,ls_v2";
	static const char banner_preauth[] = "device::features=stat_v2,ls_v2";
	const char *b = with_shell_v2 ? banner_full : banner_preauth;
	size_t blen = with_shell_v2 ? sizeof(banner_full) - 1 : sizeof(banner_preauth) - 1;
	(void)daemon_send_pkt(d, A_CNXN, d->peer_version, d->max_payload, b, blen);
}

#ifdef TINYADBD_AUTH_PASSWORD
void daemon_on_auth_passed(struct adb_daemon *d)
{
	d->authed = true;
	d->failed_auth_attempts = 0;
	daemon_send_connect(d, true);
}
#endif

static void handle_open(struct adb_daemon *d, uint32_t remote_id,
			const uint8_t *payload, size_t len)
{
	char dest[1025];
	size_t copy = len < sizeof(dest) - 1 ? len : sizeof(dest) - 1;
	memcpy(dest, payload, copy);
	dest[copy] = '\0';

	if (ta_strncmp(dest, "reboot:", 7) == 0) {
		uint32_t lid = alloc_local_id(d);
		(void)daemon_send_pkt(d, A_OKAY, lid, remote_id, NULL, 0);
		ta_reboot(dest + 7);
		(void)daemon_send_pkt(d, A_CLSE, lid, remote_id, NULL, 0);
		return;
	}

#if defined(TINYADBD_AUTH_PASSWORD) || defined(TINYADBD_AUTH_RSA)
	if (d->auth_required && !d->authed) {
#ifdef TINYADBD_AUTH_PASSWORD
		if (auth_password_supported()) {
			if (ta_strncmp(dest, "shell:", 6) == 0 ||
			    ta_strncmp(dest, "shell,", 6) == 0) {
				if (++d->failed_auth_attempts > 3)
					ta_sleep_ms(1000);
				struct adb_stream *s = alloc_stream(d, remote_id);
				if (!s) {
					(void)daemon_send_pkt(d, A_CLSE, 0, remote_id, NULL, 0);
					return;
				}
				s->kind = STREAM_SHELL;
				if (svc_shell_open_auth(d, s) < 0) {
					s->kind = STREAM_NONE;
					(void)daemon_send_pkt(d, A_CLSE, 0, remote_id, NULL, 0);
					return;
				}
				(void)daemon_send_pkt(d, A_OKAY, s->local_id, s->remote_id, NULL, 0);
				return;
			}
			static const char msg[] = "login with \"adb shell\" to continue.\r\n";
			uint32_t lid = alloc_local_id(d);
			(void)daemon_send_pkt(d, A_OKAY, lid, remote_id, NULL, 0);
			(void)daemon_send_pkt(d, A_WRTE, lid, remote_id, msg, sizeof(msg) - 1);
			(void)daemon_send_pkt(d, A_CLSE, lid, remote_id, NULL, 0);
			return;
		}
#endif
		(void)daemon_send_pkt(d, A_CLSE, 0, remote_id, NULL, 0);
		return;
	}
#endif

	struct adb_stream *s = alloc_stream(d, remote_id);
	if (!s) {
		(void)daemon_send_pkt(d, A_CLSE, 0, remote_id, NULL, 0);
		return;
	}

	int rc = -1;
	if (ta_strncmp(dest, "shell:", 6) == 0 || ta_strncmp(dest, "shell,", 6) == 0 ||
	    ta_strncmp(dest, "exec:", 5) == 0) {
		s->kind = STREAM_SHELL;
		rc = svc_shell_open(d, s, dest);
	} else if (ta_strcmp(dest, "sync:") == 0) {
		s->kind = STREAM_SYNC;
		rc = svc_sync_open(d, s);
	}

	if (rc < 0) {
		s->kind = STREAM_NONE;
		(void)daemon_send_pkt(d, A_CLSE, 0, remote_id, NULL, 0);
		return;
	}

	(void)daemon_send_pkt(d, A_OKAY, s->local_id, s->remote_id, NULL, 0);
}

static void handle_packet(struct adb_daemon *d, const struct adb_msg *hdr,
			  const uint8_t *payload)
{
	if (hdr->magic != (hdr->command ^ 0xffffffffU))
		return;

	switch (hdr->command) {
	case A_CNXN: {
		close_all_streams(d);
		d->peer_version = hdr->arg0 < A_VERSION_SKIP_CHECKSUM
					  ? A_VERSION_MIN
					  : A_VERSION_SKIP_CHECKSUM;
		d->max_payload = hdr->arg1;
		if (d->max_payload < 4096)
			d->max_payload = 4096;
		if (d->max_payload > payload_limit(d))
			d->max_payload = payload_limit(d);
#if defined(TINYADBD_AUTH_PASSWORD) || defined(TINYADBD_AUTH_RSA)
		d->auth_required = auth_is_required();
		d->authed = !d->auth_required;
		d->failed_auth_attempts = 0;
		if (d->auth_required) {
#ifdef TINYADBD_AUTH_RSA
			if (auth_generate_token(d->auth_token) == 0) {
				(void)daemon_send_pkt(d, A_AUTH, ADB_AUTH_TOKEN, 0,
						      d->auth_token, ADB_AUTH_TOKEN_SIZE);
				break;
			}
#endif
#ifdef TINYADBD_AUTH_PASSWORD
			if (auth_password_supported()) {
				daemon_send_connect(d, false);
				break;
			}
#endif
			break;
		}
#endif
		daemon_send_connect(d, true);
		break;
	}
#if defined(TINYADBD_AUTH_PASSWORD) || defined(TINYADBD_AUTH_RSA)
	case A_AUTH:
		if (!d->auth_required || d->authed)
			break;
#ifdef TINYADBD_AUTH_RSA
		if (hdr->arg0 == ADB_AUTH_SIGNATURE) {
			if (auth_rsa_verify(d->auth_token, payload, hdr->data_length)) {
				d->authed = true;
				d->failed_auth_attempts = 0;
				daemon_send_connect(d, true);
			} else {
				if (++d->failed_auth_attempts > 256)
					ta_sleep_ms(1000);
				if (auth_generate_token(d->auth_token) == 0)
					(void)daemon_send_pkt(d, A_AUTH, ADB_AUTH_TOKEN, 0,
							      d->auth_token, ADB_AUTH_TOKEN_SIZE);
			}
			break;
		}
#endif
		if (hdr->arg0 == ADB_AUTH_RSAPUBLICKEY) {
#ifdef TINYADBD_AUTH_PASSWORD
			if (auth_password_supported())
				daemon_send_connect(d, false);
#endif
		}
		break;
#endif
	case A_OPEN:
		handle_open(d, hdr->arg0, payload, hdr->data_length);
		break;
	case A_OKAY: {
		struct adb_stream *s = find_stream(d, hdr->arg1);
		if (!s)
			break;
		s->remote_ready = true;
		if (s->closing) {
			daemon_close_stream(d, s);
		} else if (s->kind == STREAM_SYNC) {
			svc_sync_on_okay(d, s);
		} else if (s->kind == STREAM_SHELL) {
			svc_shell_tick(d, s);
		}
		break;
	}
	case A_WRTE: {
		struct adb_stream *s = find_stream(d, hdr->arg1);
		if (!s) {
			(void)daemon_send_pkt(d, A_CLSE, 0, hdr->arg0, NULL, 0);
			break;
		}
		if (daemon_send_pkt(d, A_OKAY, s->local_id, s->remote_id, NULL, 0) < 0)
			break;
		if (s->kind == STREAM_SHELL)
			svc_shell_on_wrte(d, s, payload, hdr->data_length);
		else if (s->kind == STREAM_SYNC)
			svc_sync_on_wrte(d, s, payload, hdr->data_length);
		break;
	}
	case A_CLSE: {
		struct adb_stream *s = find_stream(d, hdr->arg1);
		if (s)
			stream_release(s);
		break;
	}
	default:
		break;
	}
}

static void run_session(struct adb_daemon *d)
{
	d->conn_dead = false;
	d->peer_version = A_VERSION_SKIP_CHECKSUM;
	d->max_payload = payload_limit(d);

	while (!d->conn_dead) {
		struct pollfd pfds[1 + MAX_STREAMS * 2];
		struct adb_stream *owners[1 + MAX_STREAMS * 2];
		size_t nfds = 0;
		bool has_shell = false;
		bool need_fast_reap = false;

		pfds[nfds].fd = d->tr.rx_fd;
		pfds[nfds].events = POLLIN;
		pfds[nfds].revents = 0;
		owners[nfds] = NULL;
		nfds++;

		for (int i = 0; i < MAX_STREAMS; i++) {
			struct adb_stream *s = &d->streams[i];
			if (s->kind != STREAM_SHELL)
				continue;
			has_shell = true;
			if (s->u.sh.out_fd < 0 && s->u.sh.err_fd < 0 &&
			    s->u.sh.pid > 0) {
				/* Child only needs reaping: wake on its pidfd. */
				if (s->u.sh.pid_fd >= 0) {
					pfds[nfds].fd = s->u.sh.pid_fd;
					pfds[nfds].events = POLLIN;
					pfds[nfds].revents = 0;
					owners[nfds] = NULL;
					nfds++;
				} else {
					need_fast_reap = true;
				}
				continue;
			}
			if (!s->remote_ready)
				continue;
			if (s->u.sh.out_fd >= 0) {
				pfds[nfds].fd = s->u.sh.out_fd;
				pfds[nfds].events = POLLIN;
				pfds[nfds].revents = 0;
				owners[nfds] = s;
				nfds++;
			}
			if (s->u.sh.err_fd >= 0) {
				pfds[nfds].fd = s->u.sh.err_fd;
				pfds[nfds].events = POLLIN;
				pfds[nfds].revents = 0;
				owners[nfds] = s;
				nfds++;
			}
		}

		int timeout_ms = need_fast_reap ? 10 : (has_shell ? 100 : -1);
		int rc = ta_poll(pfds, nfds, timeout_ms);
		if (rc < 0) {
			if (ta_errno() == EINTR)
				continue;
			break;
		}

		if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			struct adb_msg hdr;
			if (ta_read_all(d->tr.rx_fd, &hdr, sizeof(hdr)) < 0)
				break;
			if (hdr.data_length > payload_limit(d))
				break;
			if (hdr.data_length > 0 &&
			    ta_read_all(d->tr.rx_fd, d->rx_buf, hdr.data_length) < 0)
				break;
			handle_packet(d, &hdr, d->rx_buf);
		}

		for (size_t i = 1; i < nfds && !d->conn_dead; i++) {
			if (pfds[i].revents && owners[i] &&
			    owners[i]->kind == STREAM_SHELL && owners[i]->remote_ready) {
				svc_shell_on_fd(d, owners[i], pfds[i].fd, pfds[i].revents);
			}
		}

		for (int i = 0; i < MAX_STREAMS && !d->conn_dead; i++) {
			if (d->streams[i].kind == STREAM_SHELL)
				svc_shell_tick(d, &d->streams[i]);
		}
	}

	close_all_streams(d);
}

int main(int argc, char **argv)
{
#ifdef TINYADBD_TCP
	uint16_t tcp_port = 0;
#endif

	for (int i = 1; i < argc; i++) {
		if (ta_strcmp(argv[i], "--version") == 0 || ta_strcmp(argv[i], "-v") == 0) {
			static const char ver[] =
#ifdef TINYADBD_NOLIBC
				"tinyadbd 1.1.0 (nolibc"
#else
				"tinyadbd 1.1.0 (libc"
#endif
#ifdef TINYADBD_TCP
				",tcp"
#endif
#ifdef TINYADBD_AUTH_PASSWORD
				",pw"
#endif
#ifdef TINYADBD_AUTH_RSA
				",rsa"
#endif
				")\n";
			(void)ta_write_all(1, ver, sizeof(ver) - 1);
			return 0;
		}
#ifdef TINYADBD_TCP
		if ((ta_strcmp(argv[i], "-p") == 0 || ta_strcmp(argv[i], "--port") == 0) &&
		    i + 1 < argc) {
			tcp_port = (uint16_t)ta_atoi(argv[++i]);
		}
#endif
	}

#ifdef TINYADBD_TCP
	if (tcp_port == 0) {
		/* Match adbd: ADBD_PORT takes precedence over ADB_TCP_PORT */
		const char *env_port = ta_getenv("ADBD_PORT");
		if (!env_port || !env_port[0])
			env_port = ta_getenv("ADB_TCP_PORT");
		if (env_port && env_port[0])
			tcp_port = (uint16_t)ta_atoi(env_port);
	}
#endif

	ta_ignore_sigpipe();

	struct adb_daemon d;
	memset(&d, 0, sizeof(d));
#ifdef TINYADBD_TCP
	if (tcp_port > 0) {
		if (transport_tcp_init(&d.tr, tcp_port) < 0)
			return 1;
	} else
#endif
		transport_usb_init(&d.tr);

	d.rx_buf = (uint8_t *)ta_alloc(payload_limit(&d));
	if (!d.rx_buf)
		return 1;

#ifdef TINYADBD_TCP
	if (!d.tr.is_usb) {
		for (;;) {
			if (transport_tcp_wait_conn(&d.tr) == 0) {
				run_session(&d);
				transport_tcp_drop_conn(&d.tr);
			}
		}
	}
#endif

	for (;;) {
		if (transport_usb_wait_conn(&d.tr) == 0) {
			run_session(&d);
			transport_usb_drop_conn(&d.tr);
		}
	}
	return 0;
}
