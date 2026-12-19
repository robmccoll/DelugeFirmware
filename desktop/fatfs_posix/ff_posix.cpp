#include "fatfs/ff.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#define DIR POSIX_DIR
#include <dirent.h>
#undef DIR
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#define FF_LOG(fmt, ...) std::fprintf(stderr, fmt "\n", ##__VA_ARGS__)
EM_JS(int, wasm_try_sync_fetch, (const char* path), {
	if (typeof globalThis.__delugeSyncFetchFile === "function") {
		return globalThis.__delugeSyncFetchFile(UTF8ToString(path)) ? 1 : 0;
	}
	return 0;
});
#else
#define FF_LOG(fmt, ...) ((void)0)
static inline int wasm_try_sync_fetch(const char*) { return 0; }
#endif

namespace {

std::string g_sdRoot;
struct PosixDirState {
	POSIX_DIR* dp = nullptr;
	std::string basePath;
};
std::unordered_map<void*, PosixDirState> g_openDirs;
std::deque<void*> g_openDirOrder;
constexpr uint32_t kClusterBits = 12;
constexpr uint32_t kClusterMask = (1u << kClusterBits) - 1u;
constexpr uint32_t kPosixCsizeSectors = 64u;
constexpr uint32_t kSectorSize = 512u;
constexpr size_t kPosixClusterBytes = static_cast<size_t>(kPosixCsizeSectors) * kSectorSize; // 32768

uint32_t g_nextFileId = 1;
std::unordered_map<uint32_t, std::string> g_sclustToPath;
std::unordered_map<uint32_t, uint64_t> g_sclustToSize;
std::unordered_map<std::string, uint32_t> g_pathToSclust;
std::unordered_map<FIL*, FILE*> g_openFiles;

uint32_t registerHostPath(const std::string& fullPath) {
	auto it = g_pathToSclust.find(fullPath);
	if (it != g_pathToSclust.end()) {
		return it->second;
	}
	uint32_t base = (g_nextFileId++) << kClusterBits;
	g_pathToSclust[fullPath] = base;
	g_sclustToPath[base] = fullPath;
	return base;
}

FILE* ensureFileOpen(FIL* fp) {
	if (!fp) {
		return nullptr;
	}
	auto it = g_openFiles.find(fp);
	if (it != g_openFiles.end() && it->second != nullptr) {
		return it->second;
	}
	if (fp->obj.sclust == 0) {
		return nullptr;
	}
	auto pit = g_sclustToPath.find(fp->obj.sclust);
	if (pit == g_sclustToPath.end()) {
		return nullptr;
	}
	FILE* f = std::fopen(pit->second.c_str(), "rb");
	if (!f) {
		return nullptr;
	}
	long sz = 0;
	if (std::fseek(f, 0, SEEK_END) == 0) {
		sz = std::ftell(f);
		std::fseek(f, (fp->fptr > 0) ? static_cast<long>(fp->fptr) : 0L, SEEK_SET);
	}
	fp->obj.objsize = (sz > 0) ? static_cast<FSIZE_t>(sz) : fp->obj.objsize;
	g_openFiles[fp] = f;
	return f;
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

std::string resolveChild(const std::string& parent, const std::string& name, bool createLeaf) {
	std::string exact = parent + "/" + name;
	struct stat st{};
	if (stat(exact.c_str(), &st) == 0) {
		return exact;
	}
	POSIX_DIR* dir = ::opendir(parent.c_str());
	if (dir) {
		while (struct dirent* ent = ::readdir(dir)) {
			if (iequals(ent->d_name, name)) {
				std::string found = parent + "/" + ent->d_name;
				::closedir(dir);
				return found;
			}
		}
		::closedir(dir);
	}
	return createLeaf ? exact : std::string{};
}

std::string resolveHostPath(const char* fatPath, bool createLeaf) {
	if (g_sdRoot.empty() || !fatPath) {
		return {};
	}
	std::string p(fatPath);
	if (p.size() >= 2 && std::isdigit(static_cast<unsigned char>(p[0])) && p[1] == ':') {
		p = p.substr(2);
	}
	std::replace(p.begin(), p.end(), '\\', '/');
	while (!p.empty() && p.front() == '/') {
		p.erase(p.begin());
	}
	if (p.empty() || p == ".") {
		return g_sdRoot;
	}
	std::string cur = g_sdRoot;
	size_t pos = 0;
	while (pos < p.size()) {
		size_t slash = p.find('/', pos);
		bool isLast = (slash == std::string::npos);
		std::string part = isLast ? p.substr(pos) : p.substr(pos, slash - pos);
		pos = isLast ? p.size() : slash + 1;
		if (part.empty() || part == ".") {
			continue;
		}
		if (part == "..") {
			continue;
		}
		cur = resolveChild(cur, part, isLast && createLeaf);
		if (cur.empty()) {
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
	for (auto& kv : g_openFiles) {
		if (kv.second) {
			std::fclose(kv.second);
		}
	}
	g_openFiles.clear();
	for (auto& kv : g_openDirs) {
		if (kv.second.dp) {
			::closedir(kv.second.dp);
		}
	}
	g_openDirs.clear();
	g_openDirOrder.clear();
	g_sclustToPath.clear();
	g_sclustToSize.clear();
	g_pathToSclust.clear();
	g_nextFileId = 1;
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
		fs->fs_type = FS_FAT32;
		fs->csize = static_cast<BYTE>(kPosixCsizeSectors);
	}
	return FR_OK;
}

FRESULT f_open(FIL* fp, const TCHAR* path, BYTE mode) {
	if (!fp || !path) {
		return FR_INVALID_PARAMETER;
	}
	auto prev = g_openFiles.find(fp);
	if (prev != g_openFiles.end()) {
		if (prev->second) {
			std::fclose(prev->second);
		}
		g_openFiles.erase(prev);
	}
	std::memset(fp, 0, sizeof(FIL));

	const bool wantWrite = (mode & FA_WRITE) != 0;
	const bool create = (mode & (FA_CREATE_NEW | FA_CREATE_ALWAYS | FA_OPEN_ALWAYS | FA_OPEN_APPEND)) != 0;
	std::string host = resolveHostPath(path, create);
	if (host.empty() && !create && wasm_try_sync_fetch(path)) {
		host = resolveHostPath(path, false);
	}
	if (host.empty()) {
		FF_LOG("[ff] f_open MISS path='%s' (not resolved)", path);
		return create ? FR_NO_PATH : FR_NO_FILE;
	}

	const char* fmode = "rb";
	if (wantWrite) {
		if (mode & FA_CREATE_ALWAYS) {
			fmode = "w+b";
		}
		else if (mode & FA_CREATE_NEW) {
			struct stat st{};
			if (stat(host.c_str(), &st) == 0) {
				return FR_EXIST;
			}
			fmode = "w+b";
		}
		else if (mode & FA_OPEN_ALWAYS) {
			fmode = "a+b";
		}
		else {
			fmode = "r+b";
		}
	}

	FILE* f = std::fopen(host.c_str(), fmode);
	if (!f) {
		FF_LOG("[ff] f_open FOPEN_FAIL path='%s' host='%s' mode='%s'", path, host.c_str(), fmode);
		return create ? FR_NO_PATH : FR_NO_FILE;
	}
	long sz = 0;
	if (std::fseek(f, 0, SEEK_END) == 0) {
		sz = std::ftell(f);
		if (mode & FA_OPEN_APPEND) {
			fp->fptr = (sz > 0) ? static_cast<FSIZE_t>(sz) : 0;
		}
		else {
			std::fseek(f, 0, SEEK_SET);
			fp->fptr = 0;
		}
	}
	fp->obj.sclust = registerHostPath(host);
	fp->obj.objsize = (sz > 0) ? static_cast<FSIZE_t>(sz) : 0;
	g_sclustToSize[fp->obj.sclust] = fp->obj.objsize;
	fp->flag = mode;
	fp->err = 0;
	g_openFiles[fp] = f;
	return FR_OK;
}

FRESULT f_close(FIL* fp) {
	if (!fp) {
		return FR_INVALID_OBJECT;
	}
	auto it = g_openFiles.find(fp);
	if (it != g_openFiles.end()) {
		if (it->second) {
			std::fclose(it->second);
		}
		g_openFiles.erase(it);
	}
	fp->obj.sclust = 0;
	return FR_OK;
}

FRESULT f_read(FIL* fp, void* buff, UINT btr, UINT* br) {
	if (br) {
		*br = 0;
	}
	if (!fp || !buff) {
		return FR_INVALID_OBJECT;
	}
	FILE* f = ensureFileOpen(fp);
	if (!f) {
		fp->err = FR_INVALID_OBJECT;
		return FR_INVALID_OBJECT;
	}
	size_t n = std::fread(buff, 1, btr, f);
	fp->fptr += static_cast<FSIZE_t>(n);
	if (br) {
		*br = static_cast<UINT>(n);
	}
	return FR_OK;
}

FRESULT f_write(FIL* fp, const void* buff, UINT btw, UINT* bw) {
	if (bw) {
		*bw = 0;
	}
	if (!fp || !buff) {
		return FR_INVALID_OBJECT;
	}
	auto it = g_openFiles.find(fp);
	if (it == g_openFiles.end() || !it->second) {
		return FR_INVALID_OBJECT;
	}
	size_t n = std::fwrite(buff, 1, btw, it->second);
	fp->fptr += static_cast<FSIZE_t>(n);
	if (fp->fptr > fp->obj.objsize) {
		fp->obj.objsize = fp->fptr;
	}
	if (bw) {
		*bw = static_cast<UINT>(n);
	}
	return FR_OK;
}

FRESULT f_lseek(FIL* fp, FSIZE_t ofs) {
	if (!fp) {
		return FR_INVALID_OBJECT;
	}
	FILE* f = ensureFileOpen(fp);
	if (!f || std::fseek(f, static_cast<long>(ofs), SEEK_SET) != 0) {
		fp->err = FR_DISK_ERR;
		return FR_DISK_ERR;
	}
	fp->fptr = ofs;
	return FR_OK;
}

FRESULT f_truncate(FIL* fp) {
	if (!fp) {
		return FR_INVALID_OBJECT;
	}
	auto it = g_openFiles.find(fp);
	if (it == g_openFiles.end() || !it->second) {
		return FR_INVALID_OBJECT;
	}
	if (!(fp->flag & FA_WRITE)) {
		return FR_DENIED;
	}
	FILE* f = it->second;
	if (std::fflush(f) != 0) {
		return FR_DISK_ERR;
	}
	if (::ftruncate(fileno(f), static_cast<off_t>(fp->fptr)) != 0) {
		return FR_DISK_ERR;
	}
	if (fp->fptr < fp->obj.objsize) {
		fp->obj.objsize = fp->fptr;
	}
	return FR_OK;
}

FRESULT f_sync(FIL* fp) {
	if (!fp) {
		return FR_INVALID_OBJECT;
	}
	auto it = g_openFiles.find(fp);
	if (it == g_openFiles.end() || !it->second) {
		return FR_INVALID_OBJECT;
	}
	return (std::fflush(it->second) == 0) ? FR_OK : FR_DISK_ERR;
}

FRESULT f_stat(const TCHAR* path, FILINFO* fno) {
	if (!path) {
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
	if (fno) {
		std::memset(fno, 0, sizeof(FILINFO));
		fno->fsize = static_cast<FSIZE_t>(st.st_size);
		fno->fattrib = S_ISDIR(st.st_mode) ? AM_DIR : AM_ARC;
		std::string base = host;
		size_t slash = base.find_last_of('/');
		if (slash != std::string::npos) {
			base = base.substr(slash + 1);
		}
		std::strncpy(fno->fname, base.c_str(), sizeof(fno->fname) - 1);
	}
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
	dp->dir = reinterpret_cast<BYTE*>(d);
	return FR_OK;
}

FRESULT f_readdir(DIR* dp, FILINFO* fno) {
	if (!dp || !fno) {
		return FR_INVALID_OBJECT;
	}
	auto it = g_openDirs.find(dp->dir);
	if (it == g_openDirs.end() || !it->second.dp) {
		return FR_INVALID_OBJECT;
	}
	std::memset(fno, 0, sizeof(FILINFO));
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
	return FR_OK;
}

FRESULT f_closedir(DIR* dp) {
	// FatFS::Directory has a ~Directory() calling f_closedir() with no move constructor,
	// so returning Directory by value closes the temporary copy immediately.
	// Keep the POSIX DIR* handle alive in g_openDirs (bounded FIFO of 16 entries on f_opendir).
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
		g_sclustToSize.erase(it->second);
		g_pathToSclust.erase(it);
	}
	return FR_OK;
}

uint32_t fatfs_posix_register_dir_entry(DIR* dp, const char* fname) {
	if (!dp || !fname || !fname[0]) {
		return 0;
	}
	auto it = g_openDirs.find(dp->dir);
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
	fp->obj.sclust = sclust;
	FILE* f = ensureFileOpen(fp);
	if (!f) {
		return FR_NO_FILE;
	}
	fp->fptr = 0;
	fp->flag = FA_READ;
	fp->err = 0;
	return FR_OK;
}

DWORD clst2sect(FATFS*, DWORD clst) {
	if ((clst >> kClusterBits) == 0) {
		return 0;
	}
	const uint32_t base = clst & ~kClusterMask;
	if (g_sclustToPath.find(base) == g_sclustToPath.end()) {
		return 0;
	}
	return clst;
}

DWORD get_fat_from_fs(FATFS*, DWORD clst) {
	if ((clst >> kClusterBits) == 0) {
		return 0xFFFFFFFFu;
	}
	const uint32_t base = clst & ~kClusterMask;
	const uint32_t cidx = clst & kClusterMask;
	auto pit = g_sclustToPath.find(base);
	if (pit == g_sclustToPath.end()) {
		return 0xFFFFFFFFu;
	}
	uint64_t fsize = 0;
	auto sit = g_sclustToSize.find(base);
	if (sit != g_sclustToSize.end()) {
		fsize = sit->second;
	}
	else {
		struct stat st{};
		if (stat(pit->second.c_str(), &st) == 0 && st.st_size > 0) {
			fsize = static_cast<uint64_t>(st.st_size);
			g_sclustToSize[base] = fsize;
		}
	}
	if (fsize == 0) {
		return 0xFFFFFFFFu;
	}
	const uint64_t numClusters = ((fsize - 1u) / kPosixClusterBytes) + 1u;
	if (static_cast<uint64_t>(cidx) + 1u < numClusters && cidx < kClusterMask) {
		return base | (cidx + 1u);
	}
	return 0xFFFFFFFFu;
}

int disk_read_without_streaming_first(uint8_t, uint8_t* buff, uint32_t sector, uint32_t count) {
	if (!buff || count == 0) {
		return 0;
	}
	const size_t totalBytes = static_cast<size_t>(count) * kSectorSize;
	const uint32_t base = sector & ~kClusterMask;
	const uint32_t cidx = sector & kClusterMask;
	auto pit = g_sclustToPath.find(base);
	if ((sector >> kClusterBits) == 0 || pit == g_sclustToPath.end()) {
		FF_LOG("[ff] disk_read MISS sector=0x%x base=0x%x cidx=%u count=%u", sector, base, cidx, count);
		std::memset(buff, 0, totalBytes);
		return 1; // RES_ERROR
	}
	FILE* f = std::fopen(pit->second.c_str(), "rb");
	if (!f) {
		std::string rel = pit->second;
		if (!g_sdRoot.empty() && rel.rfind(g_sdRoot, 0) == 0) {
			rel = rel.substr(g_sdRoot.size());
			while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
		}
		if (wasm_try_sync_fetch(rel.c_str())) {
			f = std::fopen(pit->second.c_str(), "rb");
		}
	}
	if (!f) {
		FF_LOG("[ff] disk_read FOPEN_FAIL sector=0x%x path='%s'", sector, pit->second.c_str());
		std::memset(buff, 0, totalBytes);
		return 1; // RES_ERROR
	}
	const long offset = static_cast<long>(static_cast<uint64_t>(cidx) * kPosixClusterBytes);
	size_t got = 0;
	if (std::fseek(f, offset, SEEK_SET) == 0) {
		got = std::fread(buff, 1, totalBytes, f);
	}
	std::fclose(f);
	if (got < totalBytes) {
		std::memset(buff + got, 0, totalBytes - got);
	}
	static int s_okLogCount = 0;
	if (s_okLogCount < 5) {
		++s_okLogCount;
		FF_LOG("[ff] disk_read OK sector=0x%x path='%s' off=%ld got=%zu/%zu", sector, pit->second.c_str(), offset, got, totalBytes);
	}
	return 0; // RES_OK
}

} // extern "C"
