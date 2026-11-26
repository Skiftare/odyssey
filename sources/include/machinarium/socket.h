#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <sys/socket.h>
#include <machinarium/fd.h>

mm_fd_handle_t mm_socket(int, int, int);
mm_fd_handle_t mm_socket_eventfd(unsigned int, mm_fd_handle_t *);
int mm_socket_set_nonblock(mm_fd_handle_t, int);
int mm_socket_set_nodelay(mm_fd_handle_t, int);
int mm_socket_set_keepalive(mm_fd_handle_t fd, int enable, int delay,
			    int interval, int keep_count, int usr_timeout);
int mm_socket_advice_keepalive_usr_timeout(int delay, int interval,
					   int keep_count);
int mm_socket_set_nosigpipe(mm_fd_handle_t, int);
int mm_socket_set_reuseaddr(mm_fd_handle_t, int);
int mm_socket_set_reuseport(mm_fd_handle_t, int);
int mm_socket_set_nolinger(mm_fd_handle_t fd, int enable);
int mm_socket_set_ipv6only(mm_fd_handle_t, int);
int mm_socket_error(mm_fd_handle_t);
int mm_socket_connect(mm_fd_handle_t, struct sockaddr *);
int mm_socket_bind(mm_fd_handle_t, struct sockaddr *);
int mm_socket_listen(mm_fd_handle_t, int);
mm_fd_handle_t mm_socket_accept(mm_fd_handle_t, struct sockaddr *,
				 socklen_t *);
int mm_socket_write(mm_fd_handle_t, const void *, int);
int mm_socket_writev(mm_fd_handle_t, const struct iovec *, int);
int mm_socket_read(mm_fd_handle_t, void *, int);
int mm_socket_getsockname(mm_fd_handle_t, struct sockaddr *, socklen_t *);
int mm_socket_getpeername(mm_fd_handle_t, struct sockaddr *, socklen_t *);
int mm_socket_getaddrinfo(char *, char *, struct addrinfo *,
			  struct addrinfo **);
int mm_socket_read_pending(mm_fd_handle_t fd);
