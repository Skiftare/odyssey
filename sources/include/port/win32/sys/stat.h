#pragma once
#include_next <sys/stat.h>

#ifndef S_IFSOCK
#define S_IFSOCK 0xC000
#endif

#ifndef S_ISSOCK
#define S_ISSOCK(mode) (((mode) & S_IFMT) == S_IFSOCK)
#endif