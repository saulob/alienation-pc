/* readdir on Windows for folders past 260 characters, where MinGW's stops. */
#pragma once
#include <dirent.h>
#ifdef _WIN32
DIR *compat_opendir(const char *path);
struct dirent *compat_readdir(DIR *dir);
int compat_closedir(DIR *dir);
#define opendir compat_opendir
#define readdir compat_readdir
#define closedir compat_closedir
#endif
