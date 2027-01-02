/* Files, time, environment variables and other functions that need Go. */
#include "../state.h"
#include <errno.h>
#include <dirent.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int *qjs_errno(void) { return &STATE->error; }

void abort(void)
{
  host(HOST_ABORT, 0, 0, 0, 0);
  __builtin_trap();
}

void exit(int status)
{
  fflush(NULL);
  host(HOST_ABORT, 1, status, 0, 0);
  __builtin_trap();
}

/* ---- files ---- */

static int64_t file(int operation, uint64_t a, uint64_t b, uint64_t c)
{
  int64_t result = host(HOST_FILE, operation, a, b, c);
  if (result >= 0)
    return result;
  errno = -result;
  return -1;
}

int open(const char *path, int flags, ...)
{
  va_list args;
  va_start(args, flags);
  mode_t mode = flags & O_CREAT ? va_arg(args, mode_t) : 0;
  va_end(args);

  return file(FILE_OPEN, address_of(path), flags, mode);
}

int close(int fd) { return file(FILE_CLOSE, fd, 0, 0); }
ssize_t read(int fd, void *to, size_t size) { return file(FILE_READ, fd, address_of(to), size); }
ssize_t write(int fd, const void *from, size_t size) { return file(FILE_WRITE, fd, address_of(from), size); }
off_t lseek(int fd, off_t offset, int from) { return file(FILE_SEEK, fd, offset, from); }
int mkdir(const char *path, mode_t mode) { return file(FILE_MKDIR, address_of(path), mode, 0); }
int remove(const char *path) { return file(FILE_REMOVE, address_of(path), 0, 0); }
int rename(const char *from, const char *to) { return file(FILE_RENAME, address_of(from), address_of(to), 0); }

int isatty(int fd)
{
  errno = ENOTTY;
  return 0;
}

static int read_status(int operation, const char *path, struct stat *result)
{
  /* The mode, the size and the time of the last change in nanoseconds. */
  uint64_t values[3];
  if (file(operation, address_of(path), address_of(values), 0) < 0)
    return -1;
  struct timespec time = {(int64_t)values[2] / 1000000000, (int64_t)values[2] % 1000000000};
  *result = (struct stat){
      .st_nlink = 1, .st_mode = values[0], .st_size = values[1], .st_atim = time, .st_mtim = time, .st_ctim = time};
  return 0;
}

int stat(const char *path, struct stat *result) { return read_status(FILE_STAT, path, result); }
int lstat(const char *path, struct stat *result) { return read_status(FILE_LSTAT, path, result); }

int utimes(const char *path, const struct timeval times[2])
{
  return file(FILE_UTIMES, address_of(path), times[0].tv_sec * 1000000 + times[0].tv_usec,
              times[1].tv_sec * 1000000 + times[1].tv_usec);
}

/* The current directory is always "/". */
int chdir(const char *path)
{
  errno = ENOSYS;
  return -1;
}

char *getcwd(char *to, size_t size)
{
  if (size < 2)
  {
    errno = ERANGE;
    return NULL;
  }
  return strcpy(to, "/");
}

struct DIR
{
  size_t position, size;
  struct dirent entry;
  /* The names of the files. Each one ends with a zero. */
  char names[];
};

DIR *opendir(const char *path)
{
  for (size_t size = 4096;;)
  {
    DIR *directory = malloc(sizeof(DIR) + size);
    if (!directory)
      return NULL;
    /* The result is the size that is needed. */
    int64_t needed = file(FILE_LIST, address_of(path), address_of(directory->names), size);
    if (needed >= 0 && (size_t)needed <= size)
    {
      directory->position = 0;
      directory->size = needed;
      return directory;
    }
    free(directory);
    if (needed < 0)
      return NULL;
    size = needed;
  }
}

struct dirent *readdir(DIR *directory)
{
  if (directory->position >= directory->size)
    return NULL;
  const char *name = directory->names + directory->position;
  directory->position += strlen(name) + 1;
  snprintf(directory->entry.d_name, sizeof(directory->entry.d_name), "%s", name);
  return &directory->entry;
}

int closedir(DIR *directory)
{
  free(directory);
  return 0;
}

/* ---- FILE ---- */

#define BUFFER_SIZE 4096

FILE *qjs_standard_file(int fd)
{
  FILE *f = &STATE->files[fd];
  f->used = true;
  f->fd = fd;
  return f;
}

FILE *fdopen(int fd, const char *mode)
{
  for (int i = 3; i < MAX_FILES; i++)
  {
    FILE *f = &STATE->files[i];
    if (!f->used)
    {
      *f = (FILE){.fd = fd, .used = true};
      return f;
    }
  }
  errno = EMFILE;
  return NULL;
}

FILE *fopen(const char *path, const char *mode)
{
  bool both = strchr(mode, '+') != NULL;
  int flags = both ? O_RDWR : *mode == 'r' ? O_RDONLY : O_WRONLY;
  if (*mode != 'r')
    flags |= O_CREAT | (*mode == 'a' ? O_APPEND : O_TRUNC);
  if (strchr(mode, 'x'))
    flags |= O_EXCL;

  int fd = open(path, flags, 0666);
  if (fd < 0)
    return NULL;
  FILE *f = fdopen(fd, mode);
  if (!f)
    close(fd);
  return f;
}

/* Writes the buffer. */
static int flush(FILE *f)
{
  while (f->writing && f->start < f->end)
  {
    ssize_t written = write(f->fd, f->buffer + f->start, f->end - f->start);
    if (written < 0)
    {
      f->error = true;
      f->start = f->end = 0;
      return EOF;
    }
    f->start += written;
  }
  if (f->writing)
    f->start = f->end = 0;
  return 0;
}

/* Prepares the buffer for reading or writing. */
static int prepare(FILE *f, bool writing)
{
  if (!f->buffer && !(f->buffer = malloc(BUFFER_SIZE)))
  {
    f->error = true;
    return EOF;
  }
  if (f->writing == writing)
    return 0;
  if (f->writing)
  {
    if (flush(f) < 0)
      return EOF;
  }
  else if (f->end > f->start)
    lseek(f->fd, (off_t)f->start - f->end, SEEK_CUR);
  f->start = f->end = 0;
  f->writing = writing;
  return 0;
}

int fflush(FILE *f)
{
  if (f)
    return flush(f);
  int result = 0;
  for (int i = 0; i < MAX_FILES; i++)
    if (STATE->files[i].used && flush(&STATE->files[i]) < 0)
      result = EOF;
  return result;
}

int fclose(FILE *f)
{
  int result = flush(f);
  free(f->buffer);
  if (close(f->fd) < 0)
    result = EOF;
  *f = (FILE){0};
  return result;
}

/* Returns false at the end of the file. */
static bool fill_buffer(FILE *f)
{
  if (f->start < f->end)
    return true;
  ssize_t size = read(f->fd, f->buffer, BUFFER_SIZE);
  f->start = 0;
  f->end = size > 0 ? size : 0;
  if (size < 0)
    f->error = true;
  else if (size == 0)
    f->eof = true;
  return size > 0;
}

size_t fread(void *to, size_t size, size_t count, FILE *f)
{
  size_t total = size * count, done = 0;
  if (total == 0 || prepare(f, false) < 0)
    return 0;
  while (done < total && fill_buffer(f))
  {
    size_t part = f->end - f->start;
    if (part > total - done)
      part = total - done;
    memcpy((char *)to + done, f->buffer + f->start, part);
    f->start += part;
    done += part;
  }
  return done / size;
}

size_t fwrite(const void *from, size_t size, size_t count, FILE *f)
{
  size_t total = size * count, done = 0;
  if (total == 0 || prepare(f, true) < 0)
    return 0;
  while (done < total)
  {
    if (f->end == BUFFER_SIZE && flush(f) < 0)
      return done / size;
    size_t part = BUFFER_SIZE - f->end;
    if (part > total - done)
      part = total - done;
    memcpy(f->buffer + f->end, (const char *)from + done, part);
    f->end += part;
    done += part;
  }
  /* The output of scripts must appear at once. */
  if (f->fd == 2 && flush(f) < 0)
    return 0;
  return count;
}

int fgetc(FILE *f)
{
  if (prepare(f, false) < 0 || !fill_buffer(f))
    return EOF;
  return f->buffer[f->start++];
}

int fputc(int value, FILE *f)
{
  uint8_t byte = value;
  return fwrite(&byte, 1, 1, f) == 1 ? byte : EOF;
}

int fputs(const char *text, FILE *f)
{
  size_t length = strlen(text);
  return fwrite(text, 1, length, f) == length ? 0 : EOF;
}

static int print(FILE *f, const char *format, va_list args)
{
  char text[512];
  va_list again;
  va_copy(again, args);
  int length = vsnprintf(text, sizeof(text), format, args);
  if ((size_t)length < sizeof(text))
    fwrite(text, 1, length, f);
  else
  {
    char *copy = malloc(length + 1);
    if (copy)
    {
      vsnprintf(copy, length + 1, format, again);
      fwrite(copy, 1, length, f);
      free(copy);
    }
    else
      length = -1;
  }
  va_end(again);
  return length;
}

int fprintf(FILE *f, const char *restrict format, ...)
{
  va_list args;
  va_start(args, format);
  int length = print(f, format, args);
  va_end(args);
  return length;
}

int printf(const char *restrict format, ...)
{
  va_list args;
  va_start(args, format);
  int length = print(stdout, format, args);
  va_end(args);
  return length;
}

int fseek(FILE *f, long offset, int from)
{
  if (f->writing)
  {
    if (flush(f) < 0)
      return -1;
  }
  else if (from == SEEK_CUR)
    offset -= f->end - f->start;
  if (lseek(f->fd, offset, from) < 0)
    return -1;
  f->start = f->end = 0;
  f->eof = false;
  return 0;
}

long ftell(FILE *f)
{
  off_t position = lseek(f->fd, 0, SEEK_CUR);
  if (position < 0)
    return -1;
  return f->writing ? position + (f->end - f->start) : position - (f->end - f->start);
}

int feof(FILE *f) { return f->eof; }
int ferror(FILE *f) { return f->error; }
void clearerr(FILE *f) { f->eof = f->error = false; }
int fileno(FILE *f) { return f->fd; }

/* ---- time ---- */

int clock_gettime(int clock, struct timespec *result)
{
  uint64_t now = host(HOST_CLOCK, clock, 0, 0, 0);
  result->tv_sec = now / 1000000000;
  result->tv_nsec = now % 1000000000;
  return 0;
}

int gettimeofday(struct timeval *result, void *zone)
{
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  result->tv_sec = now.tv_sec;
  result->tv_usec = now.tv_nsec / 1000;
  return 0;
}

int nanosleep(const struct timespec *time, struct timespec *rest)
{
  host(HOST_SLEEP, time->tv_sec * 1000000000 + time->tv_nsec, 0, 0, 0);
  return 0;
}

/* All files that are open can always be read and written. */
int poll(struct pollfd *files, unsigned long count, int timeout_ms)
{
  for (unsigned long i = 0; i < count; i++)
    files[i].revents = files[i].events & (POLLIN | POLLOUT);
  return count;
}

int getentropy(void *to, size_t size)
{
  host(HOST_RANDOM, address_of(to), size, 0, 0);
  return 0;
}

/* ---- environment variables ---- */

static char *const no_environment[] = {NULL};

char **qjs_environ(void) { return STATE->environment ? STATE->environment : (char **)no_environment; }

static char **find_variable(const char *name)
{
  size_t length = strlen(name);
  char **variable = environ;
  while (*variable && (strncmp(*variable, name, length) || (*variable)[length] != '='))
    variable++;
  return variable;
}

char *getenv(const char *name)
{
  char *variable = *find_variable(name);
  return variable ? variable + strlen(name) + 1 : NULL;
}

int setenv(const char *name, const char *value, int overwrite)
{
  if (!*name || strchr(name, '='))
  {
    errno = EINVAL;
    return -1;
  }

  char **variable = find_variable(name);
  if (*variable && !overwrite)
    return 0;

  size_t length = strlen(name), size = length + strlen(value) + 2;
  char *text = malloc(size);
  if (!text)
    return -1;
  snprintf(text, size, "%s=%s", name, value);

  if (*variable)
    free(*variable);
  else
  {
    size_t count = variable - environ;
    char **larger = realloc(STATE->environment, (count + 2) * sizeof(*larger));
    if (!larger)
    {
      free(text);
      return -1;
    }
    STATE->environment = larger;
    variable = larger + count;
    variable[1] = NULL;
  }
  *variable = text;
  return 0;
}

int unsetenv(const char *name)
{
  char **variable = find_variable(name);
  if (!*variable)
    return 0;
  free(*variable);
  for (; *variable; variable++)
    variable[0] = variable[1];
  return 0;
}

/* ---- strings ---- */

char *strdup(const char *text)
{
  size_t size = strlen(text) + 1;
  char *copy = malloc(size);
  return copy ? memcpy(copy, text, size) : NULL;
}

char *strerror(int error)
{
  switch (error)
  {
  case 0:
    return "Success";
  case EPERM:
    return "Operation not permitted";
  case ENOENT:
    return "No such file or directory";
  case EIO:
    return "I/O error";
  case EBADF:
    return "Bad file descriptor";
  case ENOMEM:
    return "Out of memory";
  case EACCES:
    return "Permission denied";
  case EBUSY:
    return "Resource busy";
  case EEXIST:
    return "File exists";
  case ENOTDIR:
    return "Not a directory";
  case EISDIR:
    return "Is a directory";
  case EINVAL:
    return "Invalid argument";
  case EMFILE:
    return "No file descriptors available";
  case ENOTTY:
    return "Not a tty";
  case ENOSPC:
    return "No space left on device";
  case ESPIPE:
    return "Invalid seek";
  case EROFS:
    return "Read-only file system";
  case EPIPE:
    return "Broken pipe";
  case ENOSYS:
    return "Function not implemented";
  case ENOTEMPTY:
    return "Directory not empty";
  default:
    return "Unknown error";
  }
}
