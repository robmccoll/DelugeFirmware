#include "ff.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#define DIR POSIX_DIR
#include <dirent.h>
#undef DIR
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <deque>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace {

std::string g_sdRoot;
struct PosixDirState { POSIX_DIR* dp = nullptr; std::string basePath; };
std::unordered_map<void*, PosixDirState> g_openDirs;
std::deque<void*> g_openDirOrder;
uint32_t g_nextSclust = 1;
std::unordered_map<uint32_t, std::string> g_sclustToPath;
std::unordered_map<std::string, uint32_t> g_pathToSclust;
std::unordered_set<FILE*> g_validFiles;

uint32_t registerHostPath(const std::string& fullPath) {
	auto it = g_pathToSclust.find(fullPath);
	if (it != g_pathToSclust.end()) {
		return it->second;
	}
	uint32_t id = g_nextSclust++;
	g_pathToSclust[fullPath] = id;
	g_sclustToPath[id] = fullPath;
	return id;
}

bool iequals(const std::string& a, const std::string& b) {
	if (a.size() != b.size()) {
		return false;
	}
	for (size_t i = 0; i < a.size(); ++i) {
		if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
			return false;
		}
	}
	return true;
}

std::vector<std::string> splitComponents(const char* rawPath) {
	std::vector<std::string> parts;
	if (!rawPath) {
		return parts;
	}
	// Strip optional FatFs drive prefix like "0:/"
	const char* p = rawPath;
	if (p[0] && p[1] == ':') {
		p += 2;
	}
	while (*p) {
		while (*p == '/' || *p == '\\') {
			++p;
		}
		if (!*p) {
			break;
		}
		const char* start = p;
		while (*p && *p != '/' && *p != '\\') {
			++p;
		}
		std::string comp(start, static_cast<size_t>(p - start));
		if (comp == "." || comp.empty()) {
			continue;
		}
		if (comp == "..") {
			// Clamp at SD root to prevent path escape
			if (!parts.empty()) {
				parts.pop_back();
			}
			continue;
		}
		parts.push_back(std::move(comp));
	}
	return parts;
}

// Resolves a FatFs path case-insensitively inside g_sdRoot (matching FAT32 behavior).
// If createLeaf is true, missing final component keeps its requested name.
std::string resolveHostPath(const char* rawPath, bool createLeaf = false) {
	if (g_sdRoot.empty()) {
		return {};
	}
	auto parts = splitComponents(rawPath);
	std::string cur = g_sdRoot;
	for (size_t i = 0; i < parts.size(); ++i) {
		std::string candidate = cur + "/" + parts[i];
		struct stat st{};
		if (stat(candidate.c_str(), &st) == 0) {
			cur = std::move(candidate);
			continue;
		}
		// Fallback: case-insensitive scan of cur directory
		std::string matched;
		if (POSIX_DIR* d = ::opendir(cur.c_str())) {
			while (struct dirent* ent = ::readdir(d)) {
				if (iequals(ent->d_name, parts[i])) {
					matched = ent->d_name;
					break;
				}
			}
			::closedir(d);
		}
		if (!matched.empty()) {
			cur = cur + "/" + matched;
		}
		else if (createLeaf && i + 1 == parts.size()) {
			cur = std::move(candidate);
		}
		else {
			return {};
		}
	}
	return cur;
}

} // namespace

extern "C" {

FRESULT fatfs_posix_set_root(const char* rootDir) {
	if (!rootDir || !*rootDir) {
		return FR_INVALID_PARAMETER;
	}
	struct stat st{};
	if (stat(rootDir, &st) != 0 || !S_ISDIR(st.st_mode)) {
		return FR_NO_PATH;
	}
	g_sdRoot = rootDir;
	while (g_sdRoot.size() > 1 && g_sdRoot.back() == '/') {
		g_sdRoot.pop_back();
	}
	for (auto& kv : g_openDirs) {
		if (kv.second.dp) {
			::closedir(kv.second.dp);
		}
	}
	g_openDirs.clear();
	g_openDirOrder.clear();
	g_sclustToPath.clear();
	g_pathToSclust.clear();
	g_nextSclust = 1;
	return FR_OK;
}

const char* fatfs_posix_get_root(void) {
	return g_sdRoot.c_str();
}

FRESULT f_mount(FATFS* fs, const TCHAR* path, BYTE opt) {
	(void)path;
	(void)opt;
	if (g_sdRoot.empty()) {
		return FR_NOT_READY;
	}
	if (fs) {
		fs->mounted = 1;
	}
	return FR_OK;
}

FRESULT f_open(FIL* fp, const TCHAR* path, BYTE mode) {
	if (!fp || !path) {
		return FR_INVALID_PARAMETER;
	}
	*fp = {};
	const bool wantWrite = (mode & FA_WRITE) != 0;
	const bool create = (mode & (FA_CREATE_NEW | FA_CREATE_ALWAYS | FA_OPEN_ALWAYS | FA_OPEN_APPEND)) != 0;
	std::string host = resolveHostPath(path, create);
	if (host.empty()) {
		return create ? FR_NO_PATH : FR_NO_FILE;
	}

	const char* fmode = "rb";
	if ((mode & FA_CREATE_ALWAYS) == FA_CREATE_ALWAYS) {
		fmode = (mode & FA_READ) ? "w+b" : "wb";
	}
	else if ((mode & FA_OPEN_APPEND) == FA_OPEN_APPEND) {
		fmode = (mode & FA_READ) ? "a+b" : "ab";
	}
	else if (wantWrite) {
		struct stat st{};
		if (stat(host.c_str(), &st) == 0) {
			fmode = "r+b";
		}
		else if (create) {
			fmode = "w+b";
		}
		else {
			return FR_NO_FILE;
		}
	}

	FILE* f = std::fopen(host.c_str(), fmode);
	if (!f) {
		return FR_NO_FILE;
	}
	if (std::fseek(f, 0, SEEK_END) == 0) {
		long sz = std::ftell(f);
		fp->fsize = (sz > 0) ? static_cast<FSIZE_t>(sz) : 0;
		if ((mode & FA_OPEN_APPEND) == FA_OPEN_APPEND) {
			fp->fptr = fp->fsize;
		}
		else {
			std::fseek(f, 0, SEEK_SET);
			fp->fptr = 0;
		}
	}
	g_validFiles.insert(f);
	fp->fp = f;
	fp->flag = mode;
	return FR_OK;
}

FRESULT f_close(FIL* fp) {
	if (!fp || !fp->fp) {
		return FR_INVALID_OBJECT;
	}
	FILE* f = static_cast<FILE*>(fp->fp);
	if (g_validFiles.erase(f)) {
		std::fclose(f);
	}
	fp->fp = nullptr;
	return FR_OK;
}

FRESULT f_read(FIL* fp, void* buff, UINT btr, UINT* br) {
	if (br) {
		*br = 0;
	}
	if (!fp || !fp->fp || !buff) {
		return FR_INVALID_OBJECT;
	}
	FILE* f = static_cast<FILE*>(fp->fp);
	if (!g_validFiles.count(f)) {
		return FR_INVALID_OBJECT;
	}
	size_t n = std::fread(buff, 1, btr, f);
	fp->fptr += n;
	if (br) {
		*br = static_cast<UINT>(n);
	}
	return FR_OK;
}

FRESULT f_write(FIL* fp, const void* buff, UINT btw, UINT* bw) {
	if (bw) {
		*bw = 0;
	}
	if (!fp || !fp->fp || !buff) {
		return FR_INVALID_OBJECT;
	}
	FILE* f = static_cast<FILE*>(fp->fp);
	if (!g_validFiles.count(f)) {
		return FR_INVALID_OBJECT;
	}
	size_t n = std::fwrite(buff, 1, btw, f);
	fp->fptr += n;
	if (fp->fptr > fp->fsize) {
		fp->fsize = fp->fptr;
	}
	if (bw) {
		*bw = static_cast<UINT>(n);
	}
	return (n == btw) ? FR_OK : FR_DISK_ERR;
}

FRESULT f_lseek(FIL* fp, FSIZE_t ofs) {
	if (!fp || !fp->fp) {
		return FR_INVALID_OBJECT;
	}
	FILE* f = static_cast<FILE*>(fp->fp);
	if (!g_validFiles.count(f) || std::fseek(f, static_cast<long>(ofs), SEEK_SET) != 0) {
		return FR_DISK_ERR;
	}
	fp->fptr = ofs;
	return FR_OK;
}

FRESULT f_sync(FIL* fp) {
	if (!fp || !fp->fp) {
		return FR_INVALID_OBJECT;
	}
	return (std::fflush(static_cast<FILE*>(fp->fp)) == 0) ? FR_OK : FR_DISK_ERR;
}

FRESULT f_stat(const TCHAR* path, FILINFO* fno) {
	if (!path || !fno) {
		return FR_INVALID_PARAMETER;
	}
	std::string host = resolveHostPath(path, false);
	if (host.empty()) {
		return FR_NO_FILE;
	}
	struct stat st{};
	if (stat(host.c_str(), &st) != 0) {
		return FR_NO_FILE;
	}
	*fno = {};
	fno->fsize = static_cast<FSIZE_t>(st.st_size);
	fno->fattrib = S_ISDIR(st.st_mode) ? AM_DIR : AM_ARC;
	auto pos = host.find_last_of('/');
	std::string base = (pos == std::string::npos) ? host : host.substr(pos + 1);
	std::strncpy(fno->fname, base.c_str(), sizeof(fno->fname) - 1);
	return FR_OK;
}

FRESULT f_opendir(DIR* dp, const TCHAR* path) {
	if (!dp || !path) {
		return FR_INVALID_PARAMETER;
	}
	std::string host = resolveHostPath(path, false);
	if (host.empty()) {
		return FR_NO_PATH;
	}
	POSIX_DIR* d = ::opendir(host.c_str());
	if (!d) {
		return FR_NO_PATH;
	}
	while (g_openDirs.size() >= 16 && !g_openDirOrder.empty()) {
		void* oldestKey = g_openDirOrder.front();
		g_openDirOrder.pop_front();
		auto old = g_openDirs.find(oldestKey);
		if (old != g_openDirs.end()) {
			if (old->second.dp) {
				::closedir(old->second.dp);
			}
			g_openDirs.erase(old);
		}
	}
	g_openDirs[d] = PosixDirState{d, host};
	g_openDirOrder.push_back(d);
	dp->dp = d;
	return FR_OK;
}

FRESULT f_readdir(DIR* dp, FILINFO* fno) {
	if (!dp || !fno) {
		return FR_INVALID_OBJECT;
	}
	auto it = g_openDirs.find(dp->dp);
	if (it == g_openDirs.end() || !it->second.dp) {
		return FR_INVALID_OBJECT;
	}
	*fno = {};
	while (struct dirent* ent = ::readdir(it->second.dp)) {
		if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) {
			continue;
		}
		std::string full = it->second.basePath + "/" + ent->d_name;
		struct stat st{};
		if (stat(full.c_str(), &st) == 0) {
			fno->fsize = static_cast<FSIZE_t>(st.st_size);
			fno->fattrib = S_ISDIR(st.st_mode) ? AM_DIR : AM_ARC;
		}
		std::strncpy(fno->fname, ent->d_name, sizeof(fno->fname) - 1);
		return FR_OK;
	}
	fno->fname[0] = '\0';
	return FR_OK;
}

FRESULT f_closedir(DIR* dp) {
	// FatFS::Directory has a ~Directory() calling f_closedir() with no move constructor,
	// so returning Directory by value closes the temporary copy immediately.
	// Keep the POSIX DIR* handle alive in g_openDirs (bounded to 16 entries on f_opendir).
	(void)dp;
	return FR_OK;
}

FRESULT f_mkdir(const TCHAR* path) {
	if (!path) {
		return FR_INVALID_PARAMETER;
	}
	std::string host = resolveHostPath(path, true);
	if (host.empty()) {
		return FR_NO_PATH;
	}
	return (::mkdir(host.c_str(), 0755) == 0) ? FR_OK : FR_EXIST;
}

FRESULT f_unlink(const TCHAR* path) {
	if (!path) {
		return FR_INVALID_PARAMETER;
	}
	std::string host = resolveHostPath(path, false);
	if (host.empty()) {
		return FR_NO_FILE;
	}
	if (::unlink(host.c_str()) != 0) {
		return FR_DENIED;
	}
	auto it = g_pathToSclust.find(host);
	if (it != g_pathToSclust.end()) {
		g_sclustToPath.erase(it->second);
		g_pathToSclust.erase(it);
	}
	return FR_OK;
}


uint32_t fatfs_posix_register_dir_entry(DIR* dp, const char* fname) {
	if (!dp || !fname || !fname[0]) {
		return 0;
	}
	auto it = g_openDirs.find(dp->dp);
	if (it == g_openDirs.end()) {
		return 0;
	}
	std::string full = it->second.basePath + "/" + fname;
	return registerHostPath(full);
}

uint32_t fatfs_posix_register_path(const char* path) {
	if (!path || !path[0]) {
		return 0;
	}
	std::string host = resolveHostPath(path, false);
	if (host.empty()) {
		return 0;
	}
	return registerHostPath(host);
}

FRESULT fatfs_posix_open_by_sclust(FIL* fp, uint32_t sclust) {
	if (!fp || sclust == 0) {
		return FR_INVALID_OBJECT;
	}
	auto it = g_sclustToPath.find(sclust);
	if (it == g_sclustToPath.end()) {
		return FR_NO_FILE;
	}
	FILE* f = std::fopen(it->second.c_str(), "rb");
	if (!f) {
		return FR_NO_FILE;
	}
	long sz = 0;
	if (std::fseek(f, 0, SEEK_END) == 0) {
		sz = std::ftell(f);
		std::fseek(f, 0, SEEK_SET);
	}
	g_validFiles.insert(f);
	fp->fp = f;
	fp->fptr = 0;
	fp->fsize = (sz > 0) ? static_cast<FSIZE_t>(sz) : 0;
	fp->flag = FA_READ;
	return FR_OK;
}

} // extern "C"
