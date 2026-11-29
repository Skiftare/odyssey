#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <machinarium/ds/vrb.h>
#include <machinarium/macro.h>
#include <machinarium/memory.h>
#include <machinarium/machine.h>

static size_t align_by_pagesize(size_t capacity)
{
	size_t page_size;
#if defined(_WIN32)
	SYSTEM_INFO system_info;
	GetSystemInfo(&system_info);
	page_size = system_info.dwPageSize;
#else
	page_size = sysconf(_SC_PAGESIZE);
#endif

	if (capacity == 0) {
		return page_size;
	}

	return (capacity + page_size - 1) & ~(page_size - 1);
}

#if defined(_WIN32)
static int mm_vrb_windows_error_to_errno(DWORD error)
{
	switch (error) {
	case ERROR_NOT_ENOUGH_MEMORY:
	case ERROR_OUTOFMEMORY:
	case ERROR_COMMITMENT_LIMIT:
		return ENOMEM;
	case ERROR_INVALID_ADDRESS:
	case ERROR_INVALID_PARAMETER:
	case ERROR_MAPPED_ALIGNMENT:
		return EINVAL;
	default:
		return EIO;
	}
}

static int mm_vrb_create_mapping(mm_virtual_rbuf_t *vrb)
{
	HANDLE section = NULL;
	void *placeholder1 = NULL;
	void *placeholder2 = NULL;
	void *view1 = NULL;
	void *view2 = NULL;
	DWORD error;

	placeholder1 =
		VirtualAlloc2(NULL, NULL, 2 * vrb->capacity,
			      MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
			      PAGE_NOACCESS, NULL, 0);
	if (placeholder1 == NULL) {
		goto error;
	}

	if (!VirtualFree(placeholder1, vrb->capacity,
			 MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
		goto error;
	}
	placeholder2 = (uint8_t *)placeholder1 + vrb->capacity;

	ULARGE_INTEGER mapping_size;
	mapping_size.QuadPart = vrb->capacity;
	section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
				     mapping_size.HighPart,
				     mapping_size.LowPart, NULL);
	if (section == NULL) {
		goto error;
	}

	view1 = MapViewOfFile3(section, NULL, placeholder1, 0, vrb->capacity,
			      MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0);
	if (view1 == NULL) {
		goto error;
	}
	placeholder1 = NULL;

	view2 = MapViewOfFile3(section, NULL, placeholder2, 0, vrb->capacity,
			      MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0);
	if (view2 == NULL) {
		goto error;
	}
	placeholder2 = NULL;

	vrb->data = view1;
	CloseHandle(section);
	return 0;

error:
	error = GetLastError();
	if (section != NULL) {
		CloseHandle(section);
	}
	if (placeholder1 != NULL) {
		VirtualFree(placeholder1, 0, MEM_RELEASE);
	}
	if (placeholder2 != NULL) {
		VirtualFree(placeholder2, 0, MEM_RELEASE);
	}
	if (view1 != NULL) {
		UnmapViewOfFile(view1);
	}
	if (view2 != NULL) {
		UnmapViewOfFile(view2);
	}

	int err = mm_vrb_windows_error_to_errno(error);
	errno = err;
	mm_errno_set(err);
	return -1;
}
#else
static int mm_vrb_create_backing_fd(void)
{
#if defined(__linux__)
	int fd = memfd_create("virtual-ring-buffer", MFD_CLOEXEC);
	return fd;
#else
	/*
	 * macOS/BSD have no memfd_create(), so emulate anonymous shared memory
	 * via shm_open() + immediate shm_unlink() (POSIX shared memory
	 * object name is only needed to establish the mapping, unlinking
	 * it right away makes it behave like an anonymous fd)
	 */
	char name[32];
	snprintf(name, sizeof(name), "/vrb%d%x", (int)getpid(), arc4random());

	int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
	if (fd < 0) {
		mm_errno_set(errno);
		return -1;
	}
	shm_unlink(name);

	if (fcntl(fd, F_SETFD, FD_CLOEXEC) == -1) {
		int err = errno;
		close(fd);
		mm_errno_set(err);
		errno = err;
		return -1;
	}

	return fd;
#endif
}
#endif

mm_virtual_rbuf_t *mm_virtual_rbuf_create(size_t capacity)
{
	mm_virtual_rbuf_t *vrb = mm_malloc(sizeof(mm_virtual_rbuf_t));
	if (vrb == NULL) {
		mm_errno_set(ENOMEM);
		return NULL;
	}
	memset(vrb, 0, sizeof(mm_virtual_rbuf_t));

	vrb->capacity = align_by_pagesize(capacity);

#if defined(_WIN32)
	if (mm_vrb_create_mapping(vrb) == -1) {
		mm_free(vrb);
		return NULL;
	}
	return vrb;
#else
	int fd = mm_vrb_create_backing_fd();
	if (fd < 0) {
		mm_errno_set(errno);
		mm_free(vrb);
		return NULL;
	}

	if (ftruncate(fd, vrb->capacity) < 0) {
		mm_errno_set(errno);
		close(fd);
		mm_free(vrb);
		return NULL;
	}

	vrb->data = mmap(NULL, 2 * vrb->capacity, PROT_NONE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (vrb->data == MAP_FAILED) {
		mm_free(vrb);
		close(fd);
		return NULL;
	}

	void *original = mmap(vrb->data, vrb->capacity, PROT_READ | PROT_WRITE,
			      MAP_SHARED | MAP_FIXED, fd, 0);
	if (original == MAP_FAILED) {
		munmap(vrb->data, 2 * vrb->capacity);
		close(fd);
		mm_free(vrb);
		return NULL;
	}

	void *mirror =
		mmap(vrb->data + vrb->capacity, vrb->capacity,
		     PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
	if (mirror == MAP_FAILED) {
		munmap(vrb->data, 2 * vrb->capacity);
		close(fd);
		mm_free(vrb);
		return NULL;
	}

	memset(original, 0, vrb->capacity);
	close(fd);
	return vrb;
#endif

	
}

void mm_virtual_rbuf_free(mm_virtual_rbuf_t *vrb)
{
	if (vrb->data != NULL) {
#if defined(_WIN32)
		UnmapViewOfFile(vrb->data + vrb->capacity);
		UnmapViewOfFile(vrb->data);
#else
		munmap(vrb->data, 2 * vrb->capacity);
#endif
	}

	mm_free(vrb);
}

size_t mm_virtual_rbuf_capacity(const mm_virtual_rbuf_t *vrb)
{
	return vrb->capacity;
}

size_t mm_virtual_rbuf_size(const mm_virtual_rbuf_t *vrb)
{
	return vrb->wpos - vrb->rpos;
}

size_t mm_virtual_rbuf_free_size(const mm_virtual_rbuf_t *vrb)
{
	return vrb->capacity - mm_virtual_rbuf_size(vrb);
}

struct iovec mm_virtual_rbuf_write_begin(const mm_virtual_rbuf_t *vrb)
{
	size_t max = mm_virtual_rbuf_free_size(vrb);
	size_t offset = vrb->wpos % vrb->capacity;
	void *ptr = vrb->data + offset;

	return (struct iovec){
		.iov_base = ptr,
		.iov_len = max,
	};
}

void mm_virtual_rbuf_write_commit(mm_virtual_rbuf_t *vrb, size_t len)
{
	size_t avail = mm_virtual_rbuf_free_size(vrb);
	if (mm_unlikely(len > avail)) {
		/* len must be taken from corresponding write_begin call */
		abort();
	}

	vrb->wpos += len;
}

struct iovec mm_virtual_rbuf_read_begin(const mm_virtual_rbuf_t *vrb)
{
	size_t max = mm_virtual_rbuf_size(vrb);
	size_t offset = vrb->rpos % vrb->capacity;
	void *ptr = vrb->data + offset;

	return (struct iovec){
		.iov_base = ptr,
		.iov_len = max,
	};
}

void mm_virtual_rbuf_read_commit(mm_virtual_rbuf_t *vrb, size_t len)
{
	size_t avail = mm_virtual_rbuf_size(vrb);
	if (mm_unlikely(len > avail)) {
		/* len must be taken from corresponding read_begin call */
		abort();
	}

	vrb->rpos += len;

	if (vrb->rpos == vrb->wpos) {
		vrb->rpos = 0;
		vrb->wpos = 0;
	}
}

size_t mm_virtual_rbuf_read(mm_virtual_rbuf_t *vrb, void *out, size_t count)
{
	struct iovec vec = mm_virtual_rbuf_read_begin(vrb);
	if (count > vec.iov_len) {
		count = vec.iov_len;
	}

	memcpy(out, vec.iov_base, count);

	mm_virtual_rbuf_read_commit(vrb, count);

	return count;
}

size_t mm_virtual_rbuf_drain(mm_virtual_rbuf_t *vrb, size_t count)
{
	struct iovec vec = mm_virtual_rbuf_read_begin(vrb);
	if (count > vec.iov_len) {
		count = vec.iov_len;
	}

	/* reading to nowhere */

	mm_virtual_rbuf_read_commit(vrb, count);

	return count;
}

size_t mm_virtual_rbuf_write(mm_virtual_rbuf_t *vrb, const void *data,
			     size_t count)
{
	struct iovec vec = mm_virtual_rbuf_write_begin(vrb);
	if (count > vec.iov_len) {
		count = vec.iov_len;
	}

	memcpy(vec.iov_base, data, count);

	mm_virtual_rbuf_write_commit(vrb, count);

	return count;
}

int mm_virtual_rbuf_cache_init(mm_virtual_rbuf_cache_t *cache, size_t max_bufs)
{
	memset(cache, 0, sizeof(mm_virtual_rbuf_cache_t));

	cache->count = 0;
	cache->max = max_bufs;

	if (max_bufs == 0) {
		return 0;
	}

	cache->rbufs = mm_malloc(max_bufs * sizeof(mm_virtual_rbuf_t *));
	if (cache->rbufs == NULL) {
		return -1;
	}

	memset(cache->rbufs, 0, max_bufs * sizeof(mm_virtual_rbuf_t *));

	return 0;
}

void mm_virtual_rbuf_cache_destroy(mm_virtual_rbuf_cache_t *cache)
{
	for (size_t i = 0; i < cache->count; ++i) {
		mm_virtual_rbuf_free(cache->rbufs[i]);
	}

	mm_free(cache->rbufs);
}

mm_virtual_rbuf_t *mm_virtual_rbuf_cache_get(mm_virtual_rbuf_cache_t *cache)
{
	mm_virtual_rbuf_t *vrb = NULL;

	if (cache->count > 0) {
		--cache->count;

		vrb = cache->rbufs[cache->count];
		cache->rbufs[cache->count] = NULL;
	}

	if (vrb != NULL) {
		memset(vrb->data, 0, vrb->capacity);
		vrb->rpos = 0;
		vrb->wpos = 0;
	}

	return vrb;
}

void mm_virtual_rbuf_cache_put(mm_virtual_rbuf_cache_t *cache,
			       mm_virtual_rbuf_t *vrb)
{
	if (cache->count == cache->max) {
		mm_virtual_rbuf_free(vrb);
		return;
	}

	cache->rbufs[cache->count] = vrb;
	cache->count++;
}
