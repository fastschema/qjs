/* The part of the C library that the engine and the other files need. The headers with the
 * usual names include this file. */
#ifndef QJS_LIBC_H
#define QJS_LIBC_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef ptrdiff_t ssize_t;
typedef int64_t off_t;
typedef int64_t time_t;
typedef int64_t clock_t;
typedef uint32_t mode_t;

/* errno.h. The numbers are those of Linux. files.go uses the same. */
int *qjs_errno(void) __attribute__((const));
#define errno (*qjs_errno())
#define EPERM 1
#define ENOENT 2
#define EINTR 4
#define EIO 5
#define EBADF 9
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EBUSY 16
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOTTY 25
#define EFBIG 27
#define ENOSPC 28
#define ESPIPE 29
#define EROFS 30
#define EPIPE 32
#define ERANGE 34
#define ENOSYS 38
#define ENOTEMPTY 39

/* stdlib.h and malloc.h */
void *malloc(size_t size) __attribute__((malloc));
void *calloc(size_t count, size_t size) __attribute__((malloc));
void *realloc(void *memory, size_t size);
void free(void *memory);
size_t malloc_usable_size(void *memory);
void abort(void) __attribute__((noreturn));
void exit(int status) __attribute__((noreturn));
char *getenv(const char *name);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
#define abs(x) __builtin_abs(x)
#define alloca(size) __builtin_alloca(size)

/* string.h */
void *memcpy(void *restrict to, const void *restrict from, size_t size);
void *memmove(void *to, const void *from, size_t size);
void *memset(void *memory, int value, size_t size);
int memcmp(const void *a, const void *b, size_t size);
void *memchr(const void *memory, int value, size_t size);
size_t strlen(const char *text);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t size);
char *strchr(const char *text, int value);
char *strrchr(const char *text, int value);
char *strcpy(char *to, const char *from);
char *strcat(char *to, const char *from);
char *strdup(const char *text);
size_t strspn(const char *text, const char *accepted);
char *strerror(int error);
/* With -ffreestanding clang knows none of these, also not with -fbuiltin: a memcpy of 4 bytes would be a call. */
#define memcpy(to, from, size) __builtin_memcpy(to, from, size)
#define memmove(to, from, size) __builtin_memmove(to, from, size)
#define memset(memory, value, size) __builtin_memset(memory, value, size)
#define memcmp(a, b, size) __builtin_memcmp(a, b, size)
#define strlen(text) __builtin_strlen(text)

/* stdio.h */
typedef struct FILE FILE;
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
FILE *qjs_standard_file(int fd) __attribute__((const));
#define stdin qjs_standard_file(0)
#define stdout qjs_standard_file(1)
#define stderr qjs_standard_file(2)
int snprintf(char *restrict to, size_t size, const char *restrict format, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char *restrict to, size_t size, const char *restrict format, va_list args) __attribute__((format(printf, 3, 0)));
int printf(const char *restrict format, ...) __attribute__((format(printf, 1, 2)));
int fprintf(FILE *file, const char *restrict format, ...) __attribute__((format(printf, 2, 3)));
FILE *fopen(const char *path, const char *mode);
FILE *fdopen(int fd, const char *mode);
int fclose(FILE *file);
int fflush(FILE *file);
size_t fread(void *to, size_t size, size_t count, FILE *file);
size_t fwrite(const void *from, size_t size, size_t count, FILE *file);
int fgetc(FILE *file);
int fputc(int value, FILE *file);
int fputs(const char *text, FILE *file);
#define putchar(value) fputc(value, stdout)
int fseek(FILE *file, long offset, int from);
#define fseeko fseek
long ftell(FILE *file);
#define ftello ftell
int feof(FILE *file);
int ferror(FILE *file);
void clearerr(FILE *file);
int fileno(FILE *file);
int remove(const char *path);
int rename(const char *from, const char *to);

/* unistd.h and fcntl.h */
#define PATH_MAX 4096
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000
extern char **qjs_environ(void);
#define environ qjs_environ()
int open(const char *path, int flags, ...);
int close(int fd);
ssize_t read(int fd, void *to, size_t size);
ssize_t write(int fd, const void *from, size_t size);
off_t lseek(int fd, off_t offset, int from);
int isatty(int fd);
int chdir(const char *path);
char *getcwd(char *to, size_t size);
int getentropy(void *to, size_t size);

/* sys/stat.h */
struct timespec
{
  time_t tv_sec;
  long tv_nsec;
};
struct stat
{
  uint64_t st_dev, st_ino, st_nlink;
  mode_t st_mode;
  uint32_t st_uid, st_gid;
  uint64_t st_rdev;
  off_t st_size;
  int64_t st_blocks;
  struct timespec st_atim, st_mtim, st_ctim;
};
#define S_IFMT 0170000
#define S_IFIFO 0010000
#define S_IFCHR 0020000
#define S_IFDIR 0040000
#define S_IFBLK 0060000
#define S_IFREG 0100000
#define S_IFLNK 0120000
#define S_IFSOCK 0140000
#define S_ISGID 02000
#define S_ISUID 04000
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
int stat(const char *path, struct stat *result);
int lstat(const char *path, struct stat *result);
int mkdir(const char *path, mode_t mode);

/* dirent.h */
struct dirent
{
  char d_name[1024];
};
typedef struct DIR DIR;
DIR *opendir(const char *path);
struct dirent *readdir(DIR *directory);
int closedir(DIR *directory);

/* time.h and sys/time.h */
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
struct timeval
{
  time_t tv_sec;
  long tv_usec;
};
int clock_gettime(int clock, struct timespec *result);
int gettimeofday(struct timeval *result, void *zone);
int nanosleep(const struct timespec *time, struct timespec *rest);
int utimes(const char *path, const struct timeval times[2]);

/* poll.h */
#define POLLIN 1
#define POLLOUT 4
#define POLLERR 8
#define POLLHUP 16
#define POLLNVAL 32
struct pollfd
{
  int fd;
  short events, revents;
};
int poll(struct pollfd *files, unsigned long count, int timeout_ms);

/* signal.h. There are no signals. */
typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIGINT 2
#define SIGILL 4
#define SIGABRT 6
#define SIGFPE 8
#define SIGSEGV 11
#define SIGTERM 15
static inline sighandler_t signal(int number, sighandler_t handler) { return SIG_DFL; }

/* assert.h */
#ifdef NDEBUG
#define assert(x) ((void)0)
#else
#define assert(x) ((x) ? (void)0 : abort())
#endif

/* ctype.h */
static inline int isdigit(int c) { return c >= '0' && c <= '9'; }

#endif
