#ifndef TINYADBD_TRANSPORT_H
#define TINYADBD_TRANSPORT_H

#include "adb_proto.h"

struct adb_transport {
	bool is_usb;
	/* USB FunctionFS fds and reader helper */
	int ep0;
	int ep1;
	int ep2;
	pid_t usb_reader_pid;
	/* TCP listener */
	int listen_fd;
	/* Active connection pollable read fd and write fd */
	int rx_fd;
	int tx_fd;
};

/* USB FunctionFS transport */
int transport_usb_init(struct adb_transport *t);
int transport_usb_wait_conn(struct adb_transport *t);
void transport_usb_drop_conn(struct adb_transport *t);

/* TCP transport */
#ifdef TINYADBD_TCP
int transport_tcp_init(struct adb_transport *t, uint16_t port);
int transport_tcp_wait_conn(struct adb_transport *t);
void transport_tcp_drop_conn(struct adb_transport *t);
#endif

/* Packet write (handles USB 24B-header + bulk-chunks vs TCP stream) */
int transport_write_pkt(struct adb_transport *t, const struct adb_msg *hdr,
			const void *payload);

#endif /* TINYADBD_TRANSPORT_H */
