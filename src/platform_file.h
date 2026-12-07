#ifndef PLATFORM_FILE_H
#define PLATFORM_FILE_H

#include <sys/types.h>
#include <stddef.h>

/* File I/O & directory management */
int read_file(const char *path, char *buf, size_t max_len);
int write_file(const char *path, const char *content, mode_t mode);
/* Write via a fresh temp file and rename(): safe in a folder other apps can write. */
int write_file_replace(const char *path, const char *content, mode_t mode);
int append_file(const char *path, const char *content);
int mkdir_p(const char *path, mode_t mode);
/* Removes, in place, every line of text that contains needle. Returns how many it removed. */
int drop_lines_with(char *text, const char *needle);

#endif /* PLATFORM_FILE_H */
