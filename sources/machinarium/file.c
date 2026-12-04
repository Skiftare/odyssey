
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(_WIN32)
#include <io.h>
#endif

#include <machinarium/file.h>
#include <machinarium/machinarium.h>
#include <machinarium/memory.h>
#if defined(_WIN32)
#include <machinarium/win32_error.h>
#include <uv.h>
#endif

int mm_file_open(const char *path, int flags, int mode)
{
#if defined(_WIN32)
	return open(path, flags | _O_NOINHERIT, mode);
#else
	return open(path, flags | O_CLOEXEC, mode);
#endif
}

int mm_file_close(int fd)
{
	return close(fd);
}

ssize_t mm_file_read(int fd, void *buf, size_t size)
{
	ssize_t rc;
	do {
		rc = read(fd, buf, size);
	} while (rc < 0 && errno == EINTR);
	return rc;
}

ssize_t mm_file_write(int fd, const void *buf, size_t size)
{
	ssize_t rc;
	do {
		rc = write(fd, buf, size);
	} while (rc < 0 && errno == EINTR);
	return rc;
}

int mm_file_write_all(int fd, const void *buf, size_t size)
{
	size_t done = 0;
	while (done < size) {
		ssize_t rc = write(fd, (const char *)buf + done, size - done);
		if (rc < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		done += (size_t)rc;
	}
	return 0;
}

int mm_file_read_all(const char *path, char **buf, size_t *size)
{
	*buf = NULL;
	*size = 0;

	int fd = mm_file_open(path, O_RDONLY, 0);
	if (fd < 0) {
		return -1;
	}

	/* the file size is only a hint: it is zero or stale for
	 * procfs and other pseudo-files */
	size_t cap = 4096;
	mm_stat_t st;
	if (mm_file_fstat(fd, &st) == 0 && st.st_size > 0) {
		cap = (size_t)st.st_size + 1;
	}

	char *data = mm_malloc(cap);
	if (data == NULL) {
		mm_file_close(fd);
		errno = ENOMEM;
		return -1;
	}

	size_t used = 0;
	for (;;) {
		if (used + 1 == cap) {
			char *grown = mm_realloc(data, cap * 2);
			if (grown == NULL) {
				mm_free(data);
				mm_file_close(fd);
				errno = ENOMEM;
				return -1;
			}
			data = grown;
			cap *= 2;
		}

		ssize_t rc = mm_file_read(fd, data + used, cap - used - 1);
		if (rc == -1) {
			int errno_ = errno;
			mm_free(data);
			mm_file_close(fd);
			errno = errno_;
			return -1;
		}
		if (rc == 0) {
			break;
		}
		used += (size_t)rc;
	}

	mm_file_close(fd);

	data[used] = '\0';
	*buf = data;
	*size = used;
	return 0;
}

int mm_file_fsync(int fd)
{
#if defined(_WIN32)
	return _commit(fd);
#else
	return fsync(fd);
#endif
}

int mm_file_fstat(int fd, mm_stat_t *st)
{
#if defined(_WIN32)
	uv_fs_t uv_st;
	int rs = uv_fs_fstat(NULL, &uv_st, fd, NULL);
	if (rs < 0) {
		int winerr = uv_fs_get_system_error(&uv_st);
		errno = mm_win32_error_to_errno(winerr);
		uv_fs_req_cleanup(&uv_st);
		return -1;
	}
	const uv_stat_t *ust = uv_fs_get_statbuf(&uv_st);
	*st = *ust;
	uv_fs_req_cleanup(&uv_st);
	return 0;

#else
	return fstat(fd, st);
#endif
}
#if defined(_WIN32)
#define MM_WIN32_TICKS_PER_SEC 10000000LL
#define MM_WIN32_UNIX_EPOCH_TICKS 116444736000000000LL

static void mm_file_fileticks_to_timespec(uv_timespec_t *ts,  int64_t ticks)
{
	ticks -= MM_WIN32_UNIX_EPOCH_TICKS;
	ts->tv_sec = ticks / MM_WIN32_TICKS_PER_SEC;
	ts->tv_nsec =
		(int32_t)((ticks % MM_WIN32_TICKS_PER_SEC) * 100);
	if (ts->tv_nsec < 0) {
		ts->tv_sec -= 1;
		ts->tv_nsec += 1000000000;
	}
}


static int mm_file_lstat_af_unix(const char *path, mm_stat_t *st)
{
	ssize_t wlen = uv_wtf8_length_as_utf16(path);
	if (wlen < 0) {
		errno = EINVAL;
		return -1;
	}
	WCHAR *wpath = mm_malloc((size_t)wlen * sizeof(WCHAR));
	if (wpath == NULL) {
		errno = ENOMEM;
		return -1;
	}
	uv_wtf8_to_utf16(path, wpath, wlen);

	HANDLE handle = CreateFileW(
		wpath, 0,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
		NULL);
	if (handle == INVALID_HANDLE_VALUE) {
		DWORD err = GetLastError();
		mm_free(wpath);
		errno = mm_win32_error_to_errno(err);
		return -1;
	}
	mm_free(wpath);

	FILE_ATTRIBUTE_TAG_INFO tag_info;
	if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo,
					  &tag_info, sizeof(tag_info))) {
		DWORD err = GetLastError();
		CloseHandle(handle);
		errno = mm_win32_error_to_errno(err);
		return -1;
	}

	if (!(tag_info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
	    tag_info.ReparseTag != IO_REPARSE_TAG_AF_UNIX) {
		CloseHandle(handle);
		return 0;
	}

	BY_HANDLE_FILE_INFORMATION info;
	FILE_BASIC_INFO basic;
	FILE_STANDARD_INFO standard;

	if (!GetFileInformationByHandle(handle, &info)) {
		DWORD err = GetLastError();
		CloseHandle(handle);
		errno = mm_win32_error_to_errno(err);
		return -1;
	}
	if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &basic,
					  sizeof(basic))) {
		DWORD err = GetLastError();
		CloseHandle(handle);
		errno = mm_win32_error_to_errno(err);
		return -1;
	}
	if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &standard,
					  sizeof(standard))) {
		DWORD err = GetLastError();
		CloseHandle(handle);
		errno = mm_win32_error_to_errno(err);
		return -1;
	}
	CloseHandle(handle);

	memset(st, 0, sizeof(*st));
	st->st_dev = info.dwVolumeSerialNumber;
	st->st_ino = ((uint64_t)info.nFileIndexHigh << 32) |
		     info.nFileIndexLow;
	st->st_mode = S_IFSOCK | 0666;
	st->st_nlink = info.nNumberOfLinks;
	st->st_size = (int64_t)standard.EndOfFile.QuadPart;
	st->st_blocks = (uint64_t)standard.AllocationSize.QuadPart >> 9;
	st->st_blksize = 4096;
	mm_file_fileticks_to_timespec(&st->st_atim, basic.LastAccessTime.QuadPart);
	mm_file_fileticks_to_timespec(&st->st_mtim, basic.LastWriteTime.QuadPart);
	mm_file_fileticks_to_timespec(&st->st_ctim, basic.ChangeTime.QuadPart);
	mm_file_fileticks_to_timespec(&st->st_birthtim, basic.CreationTime.QuadPart);

	return 1;
}
#endif

int mm_file_lstat(const char *path, mm_stat_t *st)
{
#if defined(_WIN32)
	uv_fs_t uv_st;
	int rs = uv_fs_lstat(NULL, &uv_st, path, NULL);
	if (rs < 0) {
		int winerr = uv_fs_get_system_error(&uv_st);
		uv_fs_req_cleanup(&uv_st);
		if (winerr == ERROR_CANT_ACCESS_FILE){
			rs = mm_file_lstat_af_unix(path, st);
		}
		else{
			errno = mm_win32_error_to_errno(winerr);
		}
		if (rs == 1) {
			return 0;
		}
		if (rs == 0) {
			errno = mm_win32_error_to_errno(winerr);
		}
		return -1;
	}

	const uv_stat_t *ust = uv_fs_get_statbuf(&uv_st);

	*st = *ust;
	uv_fs_req_cleanup(&uv_st);
	return 0;

#else
	return lstat(path, st);
#endif
}

int mm_file_is_regular(int fd)
{
	mm_stat_t st;
	if (mm_file_fstat(fd, &st) == -1) {
		return -1;
	}
	return S_ISREG(st.st_mode) ? 1 : 0;
}
int mm_file_is_socket(const char *path, uint64_t *dev, uint64_t *ino)
{
	mm_stat_t st;
	if (mm_file_lstat(path, &st) == -1) {
		return -1;
	}
	if (!S_ISSOCK(st.st_mode)) {
		return 0;
	}
	if (dev) {
		*dev = st.st_dev;
	}
	if (ino) {
		*ino = st.st_ino;
	}
	return 1;
}

int mm_file_unlink(const char *path)
{
	return unlink(path);
}

int mm_file_rename(const char *oldpath, const char *newpath)
{
	return rename(oldpath, newpath);
}

int mm_file_chmod(const char *path, mode_t mode)
{
	return chmod(path, mode);
}

int mm_file_flock(int fd, int operation)
{
#if defined(_WIN32)
	HANDLE hFile = (HANDLE)_get_osfhandle(fd);
	if (hFile == INVALID_HANDLE_VALUE) {
		return -1;
	}

	OVERLAPPED overlapped = { 0 };
	DWORD low = MAXDWORD;
	DWORD high = MAXDWORD;

	if (operation & LOCK_UN) {
		if (!UnlockFileEx(hFile, 0, low, high, &overlapped)) {
			errno = mm_win32_error_to_errno(GetLastError());
			return -1;
		}
		return 0;
	}

	DWORD flags = 0;
	if (operation & LOCK_EX) {
		flags |= LOCKFILE_EXCLUSIVE_LOCK;
	}
	if (operation & LOCK_NB) {
		flags |= LOCKFILE_FAIL_IMMEDIATELY;
	}

	if (!LockFileEx(hFile, flags, 0, low, high, &overlapped)) {
		errno = mm_win32_error_to_errno(GetLastError());
		return -1;
	}
	return 0;
#else

	return flock(fd, operation);
#endif
}

int mm_file_open_dir(const char *path)
{
#if defined(_WIN32)
	SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, FALSE };
	HANDLE hDir = CreateFileA(
		path, GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
		OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);

	if (hDir == INVALID_HANDLE_VALUE) {
		DWORD err = GetLastError();
		errno = mm_win32_error_to_errno(err);
		return -1;
	}

	// Аналог проверки O_DIRECTORY (убеждаемся, что открыта именно папка, а не файл)
	BY_HANDLE_FILE_INFORMATION fileInfo;
	if (!GetFileInformationByHandle(hDir, &fileInfo) ||
	    !(fileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
		CloseHandle(hDir);
		errno = ENOTDIR;
		return -1;
	}

	int fd = _open_osfhandle((intptr_t)hDir, _O_RDONLY);
	if (fd == -1) {
		CloseHandle(hDir);
		return -1;
	}
	return fd;
#else
	return open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif
}
