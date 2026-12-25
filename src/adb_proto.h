#ifndef TINYADBD_ADB_PROTO_H
#define TINYADBD_ADB_PROTO_H

#include "compat.h"

#define A_CNXN 0x4e584e43U
#define A_AUTH 0x48545541U
#define A_OPEN 0x4e45504fU
#define A_OKAY 0x59414b4fU
#define A_CLSE 0x45534c43U
#define A_WRTE 0x45545257U

#define ADB_AUTH_TOKEN        1
#define ADB_AUTH_SIGNATURE    2
#define ADB_AUTH_RSAPUBLICKEY 3
#define ADB_AUTH_TOKEN_SIZE   20

#define A_VERSION_MIN           0x01000000U
#define A_VERSION_SKIP_CHECKSUM 0x01000001U

#define MAX_PAYLOAD (1024U * 1024U)
#define TCP_MAX_PAYLOAD (256U * 1024U)
#define MAX_STREAMS 32

struct __attribute__((packed)) adb_msg {
	uint32_t command;
	uint32_t arg0;
	uint32_t arg1;
	uint32_t data_length;
	uint32_t data_check;
	uint32_t magic;
};

/* Shell v2 packet IDs */
#define SHELL_ID_STDIN       0
#define SHELL_ID_STDOUT      1
#define SHELL_ID_STDERR      2
#define SHELL_ID_EXIT        3
#define SHELL_ID_CLOSE_STDIN 4
#define SHELL_ID_WINSIZE     5

/* Sync sub-protocol IDs */
#define MKID(a, b, c, d) \
	((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

#define ID_LSTAT_V1 MKID('S', 'T', 'A', 'T')
#define ID_STAT_V2  MKID('S', 'T', 'A', '2')
#define ID_LSTAT_V2 MKID('L', 'S', 'T', '2')
#define ID_LIST_V1  MKID('L', 'I', 'S', 'T')
#define ID_LIST_V2  MKID('L', 'I', 'S', '2')
#define ID_DENT_V1  MKID('D', 'E', 'N', 'T')
#define ID_DENT_V2  MKID('D', 'N', 'T', '2')
#define ID_SEND_V1  MKID('S', 'E', 'N', 'D')
#define ID_RECV_V1  MKID('R', 'E', 'C', 'V')
#define ID_DONE     MKID('D', 'O', 'N', 'E')
#define ID_DATA     MKID('D', 'A', 'T', 'A')
#define ID_OKAY     MKID('O', 'K', 'A', 'Y')
#define ID_FAIL     MKID('F', 'A', 'I', 'L')
#define ID_QUIT     MKID('Q', 'U', 'I', 'T')

#define SYNC_DATA_MAX (64U * 1024U)

struct __attribute__((packed)) sync_req {
	uint32_t id;
	uint32_t path_len;
};

struct __attribute__((packed)) sync_stat_v1 {
	uint32_t id;
	uint32_t mode;
	uint32_t size;
	uint32_t mtime;
};

struct __attribute__((packed)) sync_stat_v2 {
	uint32_t id;
	uint32_t error;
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

struct __attribute__((packed)) sync_dent_v1 {
	uint32_t id;
	uint32_t mode;
	uint32_t size;
	uint32_t mtime;
	uint32_t namelen;
};

struct __attribute__((packed)) sync_dent_v2 {
	uint32_t id;
	uint32_t error;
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
	uint32_t namelen;
};

struct __attribute__((packed)) sync_data_hdr {
	uint32_t id;
	uint32_t size;
};

/* Stream / daemon interface shared with services */
struct adb_stream;
struct adb_daemon;

enum stream_kind {
	STREAM_NONE = 0,
	STREAM_SHELL,
	STREAM_SYNC,
};

struct shell_state {
	pid_t pid;
	int pid_fd;     /* pollable pidfd for non-blocking reap (-1 if unavailable) */
	int in_fd;      /* write to child stdin (or pty master) */
	int out_fd;     /* read from child stdout (or pty master) */
	int err_fd;     /* read from child stderr (-1 if pty) */
	uint8_t exit_code;
	bool reaped;
	bool is_pty;
	bool v2;
	bool is_auth;
	bool exit_sent;
	/* shell_v2 input parser */
	uint8_t hdr_buf[5];
	size_t hdr_have;
	uint8_t cur_id;
	uint32_t cur_rem;
	char ctrl_buf[64];
	size_t ctrl_len;
};

enum sync_phase {
	SYNC_IDLE = 0,
	SYNC_READ_PATH,
	SYNC_SEND_HDR,
	SYNC_SEND_DATA,
	SYNC_RECV_STREAM,
};

struct sync_state {
	enum sync_phase phase;
	uint32_t req_id;
	uint32_t path_len;
	char path[1025];
	size_t path_have;
	/* SEND state */
	int fd;
	int write_errno;
	uint32_t file_mode;
	bool is_symlink;
	char link_target[1025];
	size_t link_len;
	uint8_t hdr_buf[8];
	size_t hdr_have;
	uint32_t data_rem;
	/* Outbound buffer for replies / LIST / RECV */
	uint8_t *out_buf;
	size_t out_cap;
	size_t out_len;
	size_t out_off;
	bool close_after_flush;
	uint32_t recv_batch;
};

struct adb_stream {
	enum stream_kind kind;
	uint32_t local_id;
	uint32_t remote_id;
	bool remote_ready;
	bool closing;
	union {
		struct shell_state sh;
		struct sync_state sy;
	} u;
};

/* Daemon callbacks invoked by service handlers */
bool daemon_is_usb(const struct adb_daemon *d);
uint32_t daemon_max_payload(const struct adb_daemon *d);
ssize_t daemon_send_wrte(struct adb_daemon *d, struct adb_stream *s,
			const void *data, size_t len);
void daemon_close_stream(struct adb_daemon *d, struct adb_stream *s);
#ifdef TINYADBD_AUTH_PASSWORD
void daemon_on_auth_passed(struct adb_daemon *d);
#endif

/* Auth helpers */
#if defined(TINYADBD_AUTH_PASSWORD) || defined(TINYADBD_AUTH_RSA)
bool auth_is_required(void);
#endif
#ifdef TINYADBD_AUTH_PASSWORD
const char *auth_password_cmd(void);
bool auth_password_supported(void);
int svc_shell_open_auth(struct adb_daemon *d, struct adb_stream *s);
#endif
#ifdef TINYADBD_AUTH_RSA
int auth_generate_token(uint8_t token[ADB_AUTH_TOKEN_SIZE]);
bool auth_rsa_verify(const uint8_t token[ADB_AUTH_TOKEN_SIZE],
		     const uint8_t *sig, size_t sig_len);
#endif

/* Shell service API */
int svc_shell_open(struct adb_daemon *d, struct adb_stream *s, const char *dest);
void svc_shell_on_wrte(struct adb_daemon *d, struct adb_stream *s,
		       const uint8_t *data, size_t len);
void svc_shell_on_fd(struct adb_daemon *d, struct adb_stream *s, int fd, short revents);
void svc_shell_tick(struct adb_daemon *d, struct adb_stream *s);
void svc_shell_close(struct adb_stream *s);

/* Sync service API */
int svc_sync_open(struct adb_daemon *d, struct adb_stream *s);
void svc_sync_on_wrte(struct adb_daemon *d, struct adb_stream *s,
		      const uint8_t *data, size_t len);
void svc_sync_on_okay(struct adb_daemon *d, struct adb_stream *s);
void svc_sync_close(struct adb_stream *s);

#endif /* TINYADBD_ADB_PROTO_H */
