/* dirent.h -- folders, on FatFs (kernel/syscalls.cpp) */
#ifndef PX_DIRENT_H
#define PX_DIRENT_H
#ifdef __cplusplus
extern "C" {
#endif
#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8
struct dirent { unsigned long d_ino; unsigned char d_type; char d_name[256]; };
typedef struct px_dir DIR;
DIR           *opendir(const char *path);
struct dirent *readdir(DIR *dir);
int            closedir(DIR *dir);
void           rewinddir(DIR *dir);
struct stat;
int            lstat(const char *path, struct stat *st);
#ifdef __cplusplus
}
#endif
#endif
