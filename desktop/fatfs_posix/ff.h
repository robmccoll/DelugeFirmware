// Minimal POSIX-backed FatFs shim for desktop headless Deluge builds.
// Maps FatFs API calls onto a host root directory set via fatfs_posix_set_root().
#pragma once
#define FF_DEFINED 86606
#define _FATFS 86606

#include <cstdint>
#include <cstdio>

#ifdef __cplusplus
extern "C" {
#endif

using BYTE = uint8_t;
using UINT = unsigned int;
using WORD = uint16_t;
using DWORD = uint32_t;
using FSIZE_t = uint32_t;
using TCHAR = char;

enum FRESULT {
	FR_OK = 0,
	FR_DISK_ERR,
	FR_INT_ERR,
	FR_NOT_READY,
	FR_NO_FILE,
	FR_NO_PATH,
	FR_INVALID_NAME,
	FR_DENIED,
	FR_EXIST,
	FR_INVALID_OBJECT,
	FR_WRITE_PROTECTED,
	FR_INVALID_DRIVE,
	FR_NOT_ENABLED,
	FR_NO_FILESYSTEM,
	FR_MKFS_ABORTED,
	FR_TIMEOUT,
	FR_LOCKED,
	FR_NOT_ENOUGH_CORE,
	FR_TOO_MANY_OPEN_FILES,
	FR_INVALID_PARAMETER,
};

#define FA_READ          0x01
#define FA_WRITE         0x02
#define FA_OPEN_EXISTING 0x00
#define FA_CREATE_NEW    0x04
#define FA_CREATE_ALWAYS 0x08
#define FA_OPEN_ALWAYS   0x10
#define FA_OPEN_APPEND   0x30

#define AM_DIR 0x10
#define AM_ARC 0x20

struct FATFS {
	int mounted;
};

struct FIL {
	void* fp; // FILE*
	FSIZE_t fptr;
	FSIZE_t fsize;
	BYTE flag;
};

struct DIR {
	void* dp; // DIR*
	char basePath[512];
};

struct FILINFO {
	FSIZE_t fsize;
	WORD fdate;
	WORD ftime;
	BYTE fattrib;
	TCHAR altname[13];
	TCHAR fname[256];
};

// Configure the host directory acting as the emulated SD card root.
FRESULT fatfs_posix_set_root(const char* rootDir);
const char* fatfs_posix_get_root(void);

FRESULT f_mount(FATFS* fs, const TCHAR* path, BYTE opt);
FRESULT f_open(FIL* fp, const TCHAR* path, BYTE mode);
FRESULT f_close(FIL* fp);
FRESULT f_read(FIL* fp, void* buff, UINT btr, UINT* br);
FRESULT f_write(FIL* fp, const void* buff, UINT btw, UINT* bw);
FRESULT f_lseek(FIL* fp, FSIZE_t ofs);
FRESULT f_sync(FIL* fp);
FRESULT f_stat(const TCHAR* path, FILINFO* fno);
FRESULT f_opendir(DIR* dp, const TCHAR* path);
FRESULT f_readdir(DIR* dp, FILINFO* fno);
FRESULT f_closedir(DIR* dp);
FRESULT f_mkdir(const TCHAR* path);
FRESULT f_unlink(const TCHAR* path);

#define f_tell(fp) ((fp)->fptr)
#define f_size(fp) ((fp)->fsize)
#define f_eof(fp)  (((fp)->fptr) >= ((fp)->fsize))

#ifdef __cplusplus
}
#endif
