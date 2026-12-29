#include "../android/app/src/main/cpp/guest_memory.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

using recomp_func_t = void (*)();
using GuestStop = std::runtime_error;
constexpr int ANDROID_LOG_INFO = 4;
constexpr int ANDROID_LOG_WARN = 5;
template<class... Args> inline void nfsIgnoreLog(Args&&...) {}
#define NFS_RUNTIME_LOG(...) nfsIgnoreLog(__VA_ARGS__)

struct StubMods {
    struct Entry { std::filesystem::path path; };
    const Entry* find(const std::filesystem::path&, const char*) const { return nullptr; }
};
struct StubCrashReport {
    void opened(uint32_t, const char*, long long) {}
    void read(uint32_t, long long, uint32_t, uint32_t) {}
    void missing(const char*) {}
};
StubMods gameMods;
StubCrashReport crashReport;
std::filesystem::path fileInOtherLanguage(const std::filesystem::path& path, const char*) { return path; }
bool isLocaleFile(const std::filesystem::path&) { return false; }
int openEmptyLocale() { return -1; }

std::unique_ptr<GuestMemory> memory;
std::string hostGameRoot;
uint32_t lastError = 0, result = 0, cleaned = 0;
std::vector<uint32_t> arguments;
void* ptr(uint32_t va, uint64_t bytes) { return memory->address(va, bytes); }
uint32_t read32(uint32_t va) { uint32_t value; std::memcpy(&value, ptr(va, 4), 4); return value; }
void write32(uint32_t va, uint32_t value) { std::memcpy(ptr(va, 4), &value, 4); }
uint32_t arg(unsigned index) { return arguments.at(index); }
void ret(uint32_t value, unsigned count) { result = value; cleaned = count; }
std::string guestString(uint32_t va) { return va ? std::string(static_cast<char*>(ptr(va, 1))) : std::string(); }
std::string lower(std::string value) {
    for (auto& c : value) c = char(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

#include "../android/app/src/main/cpp/guest_files.inc"

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
uint32_t invoke(recomp_func_t fn, std::initializer_list<uint32_t> args) {
    arguments = args;
    fn();
    require(cleaned == args.size(), "Argument stack cleanup mismatch");
    return result;
}
uint32_t writeStr(uint32_t va, const char* value) {
    std::strcpy(static_cast<char*>(ptr(va, std::strlen(value) + 1)), value);
    return va;
}

int main() {
    memory = std::make_unique<GuestMemory>();
    memory->commit(0x400000, 0x10000);
    char tmpl[] = "/tmp/nfsu2-filecache-XXXXXX";
    char* root = mkdtemp(tmpl);
    require(root != nullptr, "mkdtemp failed");
    hostGameRoot = root;

    try {
        std::filesystem::create_directories(hostGameRoot + "/TRACKS");
        const std::string bunPath = hostGameRoot + "/TRACKS/STREAML4RA.BUN";
        std::string payload(16384, '\0');
        for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>((i * 31u + 7u) & 0xffu);
        {
            std::ofstream out(bunPath, std::ios::binary);
            out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        }

        // First open populates the cache; repeated case-insensitive opens hit the cache.
        const uint32_t p1 = writeStr(0x400100, "C:\\nfsu2\\tracks\\streaml4ra.bun");
        const uint32_t p2 = writeStr(0x400200, "C:\\nfsu2\\TRACKS\\STREAML4RA.BUN");
        const uint32_t h1 = invoke(createFile, {p1, 0x80000000u, 1, 0, 3, 0, 0});
        require(h1 != UINT32_MAX, "Initial read-only open failed");
        require(fileCacheMisses == 1 && fileCacheHits == 0, "Expected 1 miss and 0 hits");

        const uint32_t h2 = invoke(createFile, {p2, 0x80000000u, 1, 0, 3, 0, 0});
        const uint32_t h3 = invoke(createFile, {p1, 0x80000000u, 1, 0, 3, 0, 0});
        const uint32_t h4 = invoke(createFile, {p2, 0x80000000u, 1, 0, 3, 0, 0});
        require(h2 != UINT32_MAX && h3 != UINT32_MAX && h4 != UINT32_MAX, "Cached opens failed");
        require(fileCacheMisses == 1 && fileCacheHits == 3, "Expected 1 miss and 3 hits");

        // File size and file times work directly from the cached metadata.
        require(invoke(fileSize, {h1, 0x400300}) == payload.size() && read32(0x400300) == 0, "GetFileSize mismatch");
        require(invoke(fileTime, {h2, 0x400310, 0x400320, 0x400330}) == 1 && lastError == 0, "GetFileTime failed");
        uint64_t mtime = 0;
        std::memcpy(&mtime, ptr(0x400330, 8), 8);
        require(mtime > 116444736000000000ull, "GetFileTime timestamp invalid");

        // Independent SetFilePointer & pread cursors on h1 and h2 (including >= 8192-byte read).
        require(invoke(setFilePointer, {h1, 100, 0, 0}) == 100 && lastError == 0, "h1 SEEK_SET failed");
        require(invoke(setFilePointer, {h2, 0, 0, 2}) == payload.size(), "h2 SEEK_END failed");
        require(invoke(setFilePointer, {h2, static_cast<uint32_t>(-16), 0, 1}) == payload.size() - 16, "h2 SEEK_CUR negative offset failed");
        require(invoke(setFilePointer, {h2, static_cast<uint32_t>(-20000), 0, 1}) == UINT32_MAX && lastError == 131, "Negative seek error mismatch");

        require(invoke(readFile, {h1, 0x401000, 8192, 0x400340, 0}) == 1 && read32(0x400340) == 8192, "h1 8192-byte pread failed");
        require(std::memcmp(ptr(0x401000, 8192), payload.data() + 100, 8192) == 0, "h1 read bytes mismatch");
        require(invoke(setFilePointer, {h1, 0, 0, 1}) == 8292, "h1 cursor did not advance");

        require(invoke(readFile, {h2, 0x404000, 16, 0x400344, 0}) == 1 && read32(0x400344) == 16, "h2 16-byte pread failed");
        require(std::memcmp(ptr(0x404000, 16), payload.data() + payload.size() - 16, 16) == 0, "h2 read bytes mismatch");

        // Closing h1 leaves cached fd usable for h2 and h3.
        require(closeGuestFile(h1) && closeGuestFile(h3) && closeGuestFile(h4), "closeGuestFile failed");
        require(invoke(setFilePointer, {h2, 200, 0, 0}) == 200, "h2 seek after closing h1 failed");
        require(invoke(readFile, {h2, 0x405000, 64, 0x400348, 0}) == 1 && read32(0x400348) == 64, "h2 read after closing h1 failed");
        require(std::memcmp(ptr(0x405000, 64), payload.data() + 200, 64) == 0, "h2 bytes after closing h1 mismatch");
        require(closeGuestFile(h2), "closing h2 failed");

        // Writing invalidates the read-only cache so subsequent opens see updated bytes.
        const uint32_t hw = invoke(createFile, {p2, 0x40000000u, 0, 0, 2, 0, 0});
        require(hw != UINT32_MAX, "Write open failed");
        const char updated[] = "NEW_DATA_123";
        writeStr(0x406000, updated);
        require(invoke(writeFile, {hw, 0x406000, static_cast<uint32_t>(std::strlen(updated)), 0x40034c, 0}) == 1, "WriteFile failed");
        require(closeGuestFile(hw), "close write handle failed");

        const uint32_t hr = invoke(createFile, {p1, 0x80000000u, 1, 0, 3, 0, 0});
        require(hr != UINT32_MAX && fileCacheMisses == 2, "Cache was not invalidated after write");
        require(invoke(fileSize, {hr, 0}) == std::strlen(updated), "Updated file size mismatch");
        require(invoke(readFile, {hr, 0x406100, static_cast<uint32_t>(std::strlen(updated)), 0x400350, 0}) == 1, "Read updated file failed");
        require(std::memcmp(ptr(0x406100, std::strlen(updated)), updated, std::strlen(updated)) == 0, "Updated content mismatch");
        require(closeGuestFile(hr), "close updated handle failed");

        // MoveFileA and DeleteFileA also invalidate the cache.
        const uint32_t pMoved = writeStr(0x400400, "C:\\nfsu2\\TRACKS\\MOVED.BUN");
        require(invoke(moveFile, {p2, pMoved}) == 1, "MoveFileA failed");
        require(invoke(createFile, {p1, 0x80000000u, 1, 0, 3, 0, 0}) == UINT32_MAX && lastError == 2, "Moved file still hit cache");
        const uint32_t hm = invoke(createFile, {pMoved, 0x80000000u, 1, 0, 3, 0, 0});
        require(hm != UINT32_MAX && closeGuestFile(hm), "Opening moved file failed");
        require(invoke(deleteFile, {pMoved}) == 1, "DeleteFileA failed");
        require(invoke(createFile, {pMoved, 0x80000000u, 1, 0, 3, 0, 0}) == UINT32_MAX && lastError == 2, "Deleted file still hit cache");

        // Path traversal and symlink escapes remain rejected.
        bool rejected = false;
        try { gamePath("C:\\nfsu2\\..\\escape"); } catch (const GuestStop&) { rejected = true; }
        require(rejected, "Parent traversal was not rejected");
        std::filesystem::create_symlink("/", hostGameRoot + "/escape_link");
        rejected = false;
        try { gamePath("C:\\nfsu2\\escape_link\\etc"); } catch (const GuestStop&) { rejected = true; }
        require(rejected, "Symlink escape was not rejected");

        shutdownGuestFiles();
        std::filesystem::remove_all(hostGameRoot);
        std::puts("Guest file cache passed: cache hits/misses, independent pread cursors, metadata, write/move/delete invalidation and escape rejection");
        return 0;
    } catch (...) {
        shutdownGuestFiles();
        std::filesystem::remove_all(hostGameRoot);
        throw;
    }
}
