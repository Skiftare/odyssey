
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>

#include <fcntl.h>
#if defined(__linux__)
#include <sys/eventfd.h>
#endif
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netdb.h>
#include <unistd.h>
#include <netinet/tcp.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <machinarium/machinarium.h>
#include <machinarium/fd.h>
#if defined(_WIN32)
#include <machinarium/memory.h>
#include <uv.h>
#endif

#if defined(__linux__)
#define MM_TCP_KEEPIDLE TCP_KEEPIDLE
#elif defined(__APPLE__)
#define MM_TCP_KEEPIDLE TCP_KEEPALIVE
#elif defined(TCP_KEEPIDLE)
#define MM_TCP_KEEPIDLE TCP_KEEPIDLE
#endif

#if defined(_WIN32)
static int mm_from_windows_to_posix_error(int windowserror)
{
	int rc;
	switch (windowserror) {
	case WSAEWOULDBLOCK:
		rc = EAGAIN;
		break;
	case WSAEINTR:
		rc = EINTR;
		break;
	case WSAEINPROGRESS:
		rc = EINPROGRESS;
		break;
	case WSAECONNRESET:
		rc = ECONNRESET;
		break;
	case WSAECONNABORTED:
		rc = ECONNABORTED;
		break;
	case WSAECONNREFUSED:
		rc = ECONNREFUSED;
		break;
	case WSAETIMEDOUT:
		rc = ETIMEDOUT;
		break;
	case WSAENOTCONN:
		rc = ENOTCONN;
		break;
	case WSAEADDRINUSE:
		rc = EADDRINUSE;
		break;
	case WSAEADDRNOTAVAIL:
		rc = EADDRNOTAVAIL;
		break;
	case WSAENETUNREACH:
		rc = ENETUNREACH;
		break;
	case WSAEHOSTUNREACH:
		rc = EHOSTUNREACH;
		break;
	case WSAEINVAL:
		rc = EINVAL;
		break;
	case WSAENOBUFS:
		rc = ENOBUFS;
		break;

	default:
		rc = EIO;
		break;
	}
	return rc;
}

static int mm_adapter_windowserror_to_errno(int rc)
{
	int wsa_error = rc == SOCKET_ERROR ? WSAGetLastError() : 0;
	if (rc == SOCKET_ERROR) {
		errno = mm_from_windows_to_posix_error(wsa_error);
	}
	return rc;
}

static mm_fd_handle_t mm_adapter_windows_socket_to_errno(mm_fd_handle_t fd)
{
	if (fd == MM_FD_INVALID) {
		int wsaerror = WSAGetLastError();
		errno = mm_from_windows_to_posix_error(wsaerror);
	}
	return fd;
}
#endif
mm_fd_handle_t mm_socket(int domain, int type, int protocol)
{
	/* get and return file descriptor of env socket */
	mm_fd_handle_t fd;
#if defined(_WIN32)
	fd = mm_adapter_windows_socket_to_errno(socket(domain, type, protocol));
#elif defined(SOCK_CLOEXEC)
	fd = socket(domain, type | SOCK_CLOEXEC, protocol);
#else
	fd = socket(domain, type, protocol);
	if (fd != MM_FD_INVALID) {
		fcntl(fd, F_SETFD, FD_CLOEXEC);
	}
#endif
	return fd;
}

#if defined(__linux__)

mm_fd_handle_t mm_socket_eventfd(unsigned int initval, mm_fd_handle_t *write_fd)
{
	mm_fd_handle_t fd = eventfd(initval, EFD_NONBLOCK | EFD_CLOEXEC);
	if (fd == MM_FD_INVALID) {
		return MM_FD_INVALID;
	}
	if (write_fd) {
		*write_fd = fd;
	}
	return fd;
}

#else
mm_fd_handle_t mm_socket_eventfd(unsigned int initval, mm_fd_handle_t *write_fd)
{
	mm_fd_handle_t fds[2];
#if defined(__APPLE__)
	if (pipe(fds) == -1) {
		return MM_FD_INVALID;
	}
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	fcntl(fds[0], F_SETFL, O_NONBLOCK);
	fcntl(fds[1], F_SETFL, O_NONBLOCK);
#elif defined(_WIN32)
	if (uv_socketpair(SOCK_STREAM, 0, fds, UV_NONBLOCK_PIPE,
			  UV_NONBLOCK_PIPE) < 0) {
		return MM_FD_INVALID;
	}
#else
	if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) == -1) {
		return MM_FD_INVALID;
	}
#endif
	for (unsigned int i = 0; i < initval; i++) {
		char byte =
			1; /*actually we shall check rc, rc != 1 - error while writing?*/
#if defined(_WIN32)
		send(fds[1], &byte, 1, 0);
#else
		write(fds[1], &byte, 1);
#endif
	}
	if (write_fd) {
		*write_fd = fds[1];
	}
	return fds[0];
}
#endif

int mm_socket_set_nonblock(mm_fd_handle_t fd, int enable)
{
#if defined(_WIN32)
	u_long mode = enable ? 1 : 0;
	int rc = mm_adapter_windowserror_to_errno(
		ioctlsocket(fd, FIONBIO, &mode));

	if (rc == SOCKET_ERROR) {
		return -1;
	}
	return 0;
#else

	int flags = fcntl(fd, F_GETFL, 0);
	if (flags == -1) {
		return -1;
	}
	if (enable) {
		flags |= O_NONBLOCK;
	} else {
		flags &= ~O_NONBLOCK;
	}
	int rc;
	rc = fcntl(fd, F_SETFL, flags);
	return rc;
#endif
}

int mm_socket_set_nodelay(mm_fd_handle_t fd, int enable)
{
	int rc;
	rc = setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&enable,
			sizeof(enable));
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

int mm_socket_set_keepalive(mm_fd_handle_t fd, int enable, int delay,
			    int interval, int keep_count, int usr_timeout)
{
	int rc;
	rc = setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (const char *)&enable,
			sizeof(enable));
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	if (rc == MM_NOTOK_RETCODE) {
		return MM_NOTOK_RETCODE;
	}

	if (enable) {
		rc = setsockopt(fd, IPPROTO_TCP, MM_TCP_KEEPIDLE,
				(const char *)&delay, sizeof(delay));
#if defined(_WIN32)
		rc = mm_adapter_windowserror_to_errno(rc);
#endif
		if (rc == MM_NOTOK_RETCODE) {
			return MM_NOTOK_RETCODE;
		}

		rc = setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL,
				(const char *)&interval, sizeof(interval));
#if defined(_WIN32)
		rc = mm_adapter_windowserror_to_errno(rc);
#endif
		if (rc == MM_NOTOK_RETCODE) {
			return MM_NOTOK_RETCODE;
		}

		rc = setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT,
				(const char *)&keep_count, sizeof(keep_count));
#if defined(_WIN32)
		rc = mm_adapter_windowserror_to_errno(rc);
#endif
		if (rc == MM_NOTOK_RETCODE) {
			return MM_NOTOK_RETCODE;
		}

#if defined(TCP_USER_TIMEOUT)
		rc = setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT,
				(const char *)&usr_timeout,
				sizeof(usr_timeout));
#if defined(_WIN32)
		rc = mm_adapter_windowserror_to_errno(rc);
#endif
		if (rc == MM_NOTOK_RETCODE) {
			return MM_NOTOK_RETCODE;
		}
#else
		(void)usr_timeout;
#endif
	}
	return MM_OK_RETCODE;
}

int mm_socket_advice_keepalive_usr_timeout(int delay, int interval,
					   int keep_count)
{
	/*
	 * https://habr.com/ru/articles/700470/
	 * delay, interval are in seconds
	 * usr timeout in milliseconds
	 * see man 7 tcp
	 */
	return 1000 * (delay + interval * keep_count) - 500;
}

int mm_socket_set_nosigpipe(mm_fd_handle_t fd, int enable)
{
#if defined(SO_NOSIGPIPE)
	int rc;
	rc = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&enable,
			sizeof(enable));
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	if (rc == -1) {
		return -1;
	}
	(void)fd;
	(void)enable;
	return 0;
#else
	(void)fd;
	(void)enable;
	return 0;
#endif
	(void)fd;
	(void)enable;
	return 0;
}

int mm_socket_set_reuseaddr(mm_fd_handle_t fd, int enable)
{
	int rc;
#ifdef SO_REUSEADDR
	rc = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&enable,
			sizeof(enable));
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
#else
	/* ignore reuse addr in case of not enable */
	rc = enable ? -1 : 0;
#endif

	return rc;
}

int mm_socket_set_reuseport(mm_fd_handle_t fd, int enable)
{
	int rc;
#ifdef SO_REUSEPORT
	rc = setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, (const char *)&enable,
			sizeof(enable));
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
#else
	/* ignore reuse port in case of not enable */
	rc = enable ? -1 : 0;
#endif

	return rc;
}

int mm_socket_set_nolinger(mm_fd_handle_t fd, int enable)
{
	int rc;
	struct linger linger = { .l_linger = 0, .l_onoff = enable };
	rc = setsockopt(fd, SOL_SOCKET, SO_LINGER, (const char *)&linger,
			sizeof(linger));
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

int mm_socket_set_ipv6only(mm_fd_handle_t fd, int enable)
{
	int rc;
	rc = setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&enable,
			sizeof(enable));
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

int mm_socket_error(mm_fd_handle_t fd)
{
	int error;
	socklen_t errorsize = sizeof(error);
	int rc;
	rc = getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&error, &errorsize);
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	if (rc == -1) {
		return -1;
	}
#if defined(_WIN32)
	if (error != 0) {
		error = mm_from_windows_to_posix_error(error);
	}
#endif
	return error;
}

int mm_socket_connect(mm_fd_handle_t fd, struct sockaddr *sa)
{
	int addrlen;
	if (sa->sa_family == AF_INET) {
		addrlen = sizeof(struct sockaddr_in);
	} else if (sa->sa_family == AF_INET6) {
		addrlen = sizeof(struct sockaddr_in6);
	} else if (sa->sa_family == AF_UNIX) {
		addrlen = sizeof(struct sockaddr_un);
	} else {
		errno = EINVAL;
		return -1;
	}
	int rc;
	rc = connect(fd, sa, addrlen);
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

int mm_socket_bind(mm_fd_handle_t fd, struct sockaddr *sa)
{
	int addrlen;
	if (sa->sa_family == AF_INET) {
		addrlen = sizeof(struct sockaddr_in);
	} else if (sa->sa_family == AF_INET6) {
		addrlen = sizeof(struct sockaddr_in6);
	} else if (sa->sa_family == AF_UNIX) {
		addrlen = sizeof(struct sockaddr_un);
	} else {
		errno = EINVAL;
		return -1;
	}
	int rc;
	rc = bind(fd, sa, addrlen);
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

int mm_socket_listen(mm_fd_handle_t fd, int backlog)
{
	int rc;
	rc = listen(fd, backlog);
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

mm_fd_handle_t mm_socket_accept(mm_fd_handle_t fd, struct sockaddr *sa,
				socklen_t *slen)
{
	mm_fd_handle_t rc;
#if defined(__linux__)
	rc = accept4(fd, sa, slen, SOCK_CLOEXEC | SOCK_NONBLOCK);
#elif defined(_WIN32)
	rc = mm_adapter_windows_socket_to_errno(accept(fd, sa, slen));
	if (rc != MM_FD_INVALID) {
		if (mm_socket_set_nonblock(rc, 1) == -1) {
			closesocket(rc);
			return MM_FD_INVALID;
		}
	}
#else
	rc = accept(fd, sa, slen);
	if (rc != MM_FD_INVALID) {
		fcntl(rc, F_SETFD, FD_CLOEXEC);
		mm_socket_set_nonblock(rc, 1);
	}
#endif
	return rc;
}

int mm_socket_write(mm_fd_handle_t fd, const void *buf, int size)
{
	int rc;
#if defined(_WIN32)
	rc = send(fd, (const char *)buf, size, 0);
	rc = mm_adapter_windowserror_to_errno(rc);
#else
	rc = write(fd, buf, size);
#endif
	return rc;
}

int mm_socket_writev(mm_fd_handle_t fd, const struct iovec *iov, int iovc)
{
#if defined(_WIN32)
	if (iovc < 0) {
		errno = EINVAL;
		return -1;
	}
	if (iovc == 0) {
		return 0;
	}

	WSABUF stack_bufs[16];
	WSABUF *bufs = stack_bufs;

	if (iovc > 16) {
		bufs = mm_malloc(sizeof(*bufs) * (size_t)iovc);
		if (bufs == NULL) {
			errno = ENOMEM;
			return -1;
		}
	}

	for (int i = 0; i < iovc; ++i) {
		bufs[i].buf = (CHAR *)iov[i].iov_base;
		bufs[i].len = (ULONG)iov[i].iov_len;
	}

	DWORD bytes_sent = 0;
	int rc = WSASend((SOCKET)fd, bufs, (DWORD)iovc, &bytes_sent, 0, NULL,
			 NULL);
	int wsa_error = rc == SOCKET_ERROR ? WSAGetLastError() : 0;

	if (bufs != stack_bufs) {
		mm_free(bufs);
	}

	if (rc == SOCKET_ERROR) {
		errno = mm_from_windows_to_posix_error(wsa_error);
		return -1;
	}
	return (int)bytes_sent;
#else
	return writev(fd, iov, iovc);
#endif
}

int mm_socket_read(mm_fd_handle_t fd, void *buf, int size)
{
#if defined(_WIN32)
	int rc = mm_adapter_windowserror_to_errno(
		recv((SOCKET)fd, (char *)buf, size, 0));
	if (rc == SOCKET_ERROR) {
		return -1;
	}
	return rc;
#else
	int rc;
	rc = read(fd, buf, size);

	return rc;
#endif
}

int mm_socket_read_pending(mm_fd_handle_t fd)
{
#if defined(_WIN32)
	u_long nbytes;
	int rc = mm_adapter_windowserror_to_errno(
		ioctlsocket(fd, FIONREAD, &nbytes));

	if (rc == SOCKET_ERROR) {
		return -1;
	}
#else
	int nbytes;
	int rc = ioctl(fd, FIONREAD, &nbytes);
	if (rc == -1) {
		return -1;
	}
#endif

	return nbytes > 0;
}

int mm_socket_getsockname(mm_fd_handle_t fd, struct sockaddr *sa,
			  socklen_t *salen)
{
	int rc;
	rc = getsockname(fd, sa, salen);
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

int mm_socket_getpeername(mm_fd_handle_t fd, struct sockaddr *sa,
			  socklen_t *salen)
{
	int rc;
	rc = getpeername(fd, sa, salen);
#if defined(_WIN32)
	rc = mm_adapter_windowserror_to_errno(rc);
#endif
	return rc;
}

int mm_socket_getaddrinfo(char *node, char *service, struct addrinfo *hints,
			  struct addrinfo **res)
{
	int rc;
	rc = getaddrinfo(node, service, hints, res);
	return rc;
}
