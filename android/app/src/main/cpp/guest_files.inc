#ifndef NFS_HAS_FILE_IO_OUTSIDE_MACHINE
template<class Fn> void runWorkerFileIoOutsideMachine(const char*,uint32_t,Fn&& fn){fn();}
#endif
std::string guestWorkingDirectory="C:\\nfsu2";
std::string cachedRootSource;
std::filesystem::path cachedCanonicalRoot;
const std::filesystem::path& canonicalGameRoot(){
    if(cachedRootSource!=hostGameRoot){
        cachedRootSource=hostGameRoot;
        cachedCanonicalRoot=std::filesystem::weakly_canonical(hostGameRoot);
    }
    return cachedCanonicalRoot;
}
void logicalDrives(){ret(4,0);}
void driveType(){auto path=lower(guestString(arg(0)));ret(path.empty()||path.rfind("c:",0)==0?3:1,1);}
uint32_t fileError(){switch(errno){case ENOENT:return 2;case EACCES:case EPERM:return 5;case EEXIST:return 80;case ENOSPC:return 112;case EBADF:return 6;default:return 1;}}
// mods: false for writes and logical names, which stay in the game folder (game_mods.h).
std::filesystem::path gamePath(std::string guest,bool mods=true){
    std::replace(guest.begin(),guest.end(),'\\','/');auto normalized=lower(guest);
    if(normalized=="c:/nfsu2")guest.clear();
    else if(normalized.rfind("c:/nfsu2/",0)==0)guest=guest.substr(9);
    else if(guest.find(':')!=std::string::npos||guest.rfind("//",0)==0)throw GuestStop("Unsupported guest path: "+guest);
    else {if(!guest.empty()&&guest.front()=='/')guest.erase(0,1);else{auto current=guestWorkingDirectory.substr(8);std::replace(current.begin(),current.end(),'\\','/');if(!current.empty())guest=current+"/"+guest;}}
    auto relative=std::filesystem::path(guest).lexically_normal();for(const auto& part:relative)if(part=="..")throw GuestStop("Guest path leaves nfsu2: "+guest);
    if(mods)if(auto* mod=gameMods.find(relative,"NFSU2"))return mod->path;
    auto result=std::filesystem::path(hostGameRoot);
    for(const auto& part:relative){if(part==".")continue;std::error_code error;bool found=false;
        for(auto& entry:std::filesystem::directory_iterator(result,error))if(lower(entry.path().filename().string())==lower(part.string())){result=entry.path();found=true;break;}
        if(!found)result/=part;
    }
    if(std::error_code error;mods&&!std::filesystem::exists(result,error))result=fileInOtherLanguage(result,"NFSU2");
    const auto& root=canonicalGameRoot();auto resolved=std::filesystem::weakly_canonical(result);
    auto check=resolved.lexically_relative(root);for(const auto& part:check)if(part=="..")throw GuestStop("Guest symlink leaves data root");return resolved;
}
struct SharedReadFile {
    int fd=-1;
    long long size=-1;
    timespec mtim{},atim{};
    std::string filename;
    uint64_t lastUse=0;
    ~SharedReadFile(){if(fd>=0)::close(fd);}
};
struct GuestFile {
    int fd=-1;
    std::shared_ptr<SharedReadFile> shared;
    int64_t offset=0;
};
std::unordered_map<uint32_t,GuestFile> fileHandles;
std::unordered_map<std::string,std::shared_ptr<SharedReadFile>> readOnlyFileCache;
std::unordered_map<std::string,uint32_t> guestFileOpenLogs;
uint64_t readOnlyCacheTick=0,fileCacheHits=0,fileCacheMisses=0;
uint32_t nextFileHandle=0xf0060000;
uint64_t takeFileCacheHits(){uint64_t v=fileCacheHits;fileCacheHits=0;return v;}
uint64_t takeFileCacheMisses(){uint64_t v=fileCacheMisses;fileCacheMisses=0;return v;}
void invalidateReadOnlyFileCache(){readOnlyFileCache.clear();}
std::string readOnlyCacheKey(const std::string& rawGuest){
    std::string normalized=rawGuest;
    std::replace(normalized.begin(),normalized.end(),'\\','/');
    return hostGameRoot+'\n'+lower(guestWorkingDirectory)+'\n'+lower(normalized);
}
// The game skips its CD-drive check when the game folder holds a file named
// "foobar" (its developer switch, 0x0057CAC0("foobar")). Copies made without
// it showed the insert-disc MessageBoxA. Present it as an empty file when absent.
bool discCheckSwitch(const std::filesystem::path& path){
    std::error_code error;
    return lower(path.filename().string())=="foobar"&&!std::filesystem::exists(path,error)&&
        std::filesystem::weakly_canonical(path.parent_path())==canonicalGameRoot();
}
bool closeGuestFile(uint32_t handle){
    auto file=fileHandles.find(handle);if(file==fileHandles.end())return false;
    if(!file->second.shared)::close(file->second.fd);
    fileHandles.erase(file);return true;
}
void fileType(){
    uint32_t handle=arg(0);
    if(handle>=0xf0000200u&&handle<=0xf0000208u){ret(2,1);return;}
    if(fileHandles.find(handle)!=fileHandles.end()){ret(1,1);return;}
    lastError=6;ret(0,1);
}
void longPath(){
    auto guestPath=guestString(arg(0));auto path=gamePath(guestPath,false);std::error_code error;if(!std::filesystem::exists(path,error)&&!std::filesystem::exists(gamePath(guestPath),error)){lastError=2;ret(0,3);return;}
    auto relative=path.lexically_relative(canonicalGameRoot()).string();
    std::string result="C:\\nfsu2";if(relative!="."&&!relative.empty())result+="\\"+relative;std::replace(result.begin(),result.end(),'/','\\');
    if(arg(2)<=result.size()){ret(result.size()+1,3);return;}std::memcpy(ptr(arg(1),result.size()+1),result.c_str(),result.size()+1);ret(result.size(),3);
}
void createFile(){
    std::string rawPath=guestString(arg(0));
    uint32_t access=arg(1),disposition=arg(4),flags=arg(5);
    if(flags&0x40000000u)throw GuestStop("Overlapped CreateFile requires asynchronous file service");
    bool pureReadOnly=(disposition==3&&!(access&0x40000000u));
    if(pureReadOnly){
        auto key=readOnlyCacheKey(rawPath);
        if(auto cached=readOnlyFileCache.find(key);cached!=readOnlyFileCache.end()){
            ++fileCacheHits;
            auto entry=cached->second;
            entry->lastUse=++readOnlyCacheTick;
            uint32_t handle=nextFileHandle++;
            fileHandles.emplace(handle,GuestFile{entry->fd,entry,0});
            crashReport.opened(handle,entry->filename.c_str(),entry->size);
            if(++guestFileOpenLogs[entry->filename]<=3)
                NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","Guest file %s access=%x disposition=%u (cached)",entry->filename.c_str(),access,disposition);
            lastError=0;ret(handle,7);return;
        }
        ++fileCacheMisses;
        auto path=gamePath(rawPath,true);
        bool isSwitch=discCheckSwitch(path);
        std::string filename=path.filename().string();
        int descriptor=-1,openError=0;
        struct stat opened{};bool hasStat=false;
        if(isSwitch){
            descriptor=::open("/dev/null",O_RDONLY|O_CLOEXEC);
            openError=errno;
        }else{
            runWorkerFileIoOutsideMachine("CreateFileA",0,[&]{
                descriptor=::open(path.c_str(),O_RDONLY|O_CLOEXEC);
                openError=errno;
                if(descriptor>=0&&!::fstat(descriptor,&opened))hasStat=true;
            });
        }
        if(descriptor<0||++guestFileOpenLogs[filename]<=3)
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","Guest file %s access=%x disposition=%u",filename.c_str(),access,disposition);
        errno=openError;
        bool usedFallbackLocale=false;
        if(descriptor<0&&errno==ENOENT&&isLocaleFile(path)){
            descriptor=openEmptyLocale();
            if(descriptor<0)errno=ENOENT;
            else usedFallbackLocale=true;
        }
        if(descriptor<0){crashReport.missing(filename.c_str());errno=openError;lastError=fileError();ret(UINT32_MAX,7);return;}
        uint32_t handle=nextFileHandle++;
        if(!isSwitch&&!usedFallbackLocale&&hasStat&&S_ISREG(opened.st_mode)){
            std::shared_ptr<SharedReadFile> entry;
            if(auto existing=readOnlyFileCache.find(key);existing!=readOnlyFileCache.end()){
                ::close(descriptor);
                entry=existing->second;
                entry->lastUse=++readOnlyCacheTick;
            }else{
                if(readOnlyFileCache.size()>=64){
                    auto victim=readOnlyFileCache.begin();
                    for(auto it=std::next(readOnlyFileCache.begin());it!=readOnlyFileCache.end();++it)
                        if(it->second->lastUse<victim->second->lastUse)victim=it;
                    readOnlyFileCache.erase(victim);
                }
                entry=std::make_shared<SharedReadFile>();
                entry->fd=descriptor;
                entry->size=static_cast<long long>(opened.st_size);
                entry->mtim=opened.st_mtim;
                entry->atim=opened.st_atim;
                entry->filename=filename;
                entry->lastUse=++readOnlyCacheTick;
                readOnlyFileCache.emplace(std::move(key),entry);
            }
            fileHandles.emplace(handle,GuestFile{entry->fd,entry,0});
            crashReport.opened(handle,entry->filename.c_str(),entry->size);
            lastError=0;ret(handle,7);return;
        }
        fileHandles.emplace(handle,GuestFile{descriptor,nullptr,0});
        crashReport.opened(handle,filename.c_str(),hasStat?static_cast<long long>(opened.st_size):(::fstat(descriptor,&opened)?-1:static_cast<long long>(opened.st_size)));
        lastError=0;ret(handle,7);return;
    }
    invalidateReadOnlyFileCache();
    auto path=gamePath(rawPath,false);
    int options=access&0x40000000u?(access&0x80000000u?O_RDWR:O_WRONLY):O_RDONLY;
    switch(disposition){case 1:options|=O_CREAT|O_EXCL;break;case 2:options|=O_CREAT|O_TRUNC;break;case 3:break;case 4:options|=O_CREAT;break;case 5:options|=O_TRUNC;break;default:lastError=87;ret(UINT32_MAX,7);return;}
    bool existed=std::filesystem::exists(path);
    int descriptor=::open(path.c_str(),options|O_CLOEXEC,0600);int openError=errno;
    std::string filename=path.filename().string();
    if(descriptor<0||++guestFileOpenLogs[filename]<=3)
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","Guest file %s access=%x disposition=%u",filename.c_str(),access,disposition);
    errno=openError;
    if(descriptor<0&&disposition==3){crashReport.missing(filename.c_str());errno=openError;}
    if(descriptor<0){lastError=fileError();ret(UINT32_MAX,7);return;}
    uint32_t handle=nextFileHandle++;fileHandles.emplace(handle,GuestFile{descriptor,nullptr,0});
    {struct stat opened{};crashReport.opened(handle,filename.c_str(),fstat(descriptor,&opened)?-1:static_cast<long long>(opened.st_size));}
    lastError=(disposition==2||disposition==4)&&existed?183:0;ret(handle,7);
}
void readFile(){
    uint32_t handleId=arg(0),bufVa=arg(1),wanted=arg(2),outVa=arg(3),overlapped=arg(4);
    auto file=fileHandles.find(handleId);if(file==fileHandles.end()){lastError=6;ret(0,5);return;}
    if(overlapped)throw GuestStop("Overlapped ReadFile pending");
    // ReadFile on a Windows disk file returns everything up to the end of the file;
    // read() on Android's shared storage (FUSE) may return less, and the game used the
    // rest of its buffer as loaded data (chunk walks and string reads off the end of
    // guest memory a few seconds after start or while streaming the world).
    if(outVa)write32(outVa,0);
    auto* target=static_cast<uint8_t*>(ptr(bufVa,wanted));
    if(file->second.shared){
        auto shared=file->second.shared;
        int64_t start=file->second.offset;
        uint32_t total=0;int ioError=0;
        auto doPread=[&]{
            while(total<wanted){
                ssize_t count=::pread(shared->fd,target+total,wanted-total,off_t(start+total));
                if(count<0){if(errno==EINTR)continue;ioError=errno;break;}
                if(!count)break;
                total+=uint32_t(count);
            }
        };
        if(wanted>=4096u)runWorkerFileIoOutsideMachine("ReadFile",handleId,doPread);
        else doPread();
        if(ioError){errno=ioError;lastError=fileError();ret(0,5);return;}
        auto it=fileHandles.find(handleId);
        if(it!=fileHandles.end())it->second.offset=start+int64_t(total);
        if(total<wanted&&start>=0&&shared->size>=0&&total<uint64_t(shared->size>start?shared->size-start:0)){
            static unsigned logged=0;
            if(++logged<=24)
                NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"NFSU2","Guest ReadFile short: %s wanted %u at %lld, got %u, file size %lld",
                    shared->filename.c_str(),unsigned(wanted),(long long)start,unsigned(total),shared->size);
        }
        crashReport.read(handleId,static_cast<long long>(start),wanted,total);
        if(outVa)write32(outVa,total);ret(1,5);return;
    }
    int fd=file->second.fd;
    uint32_t total=0;off_t start=::lseek(fd,0,SEEK_CUR);
    while(total<wanted){
        ssize_t count=::read(fd,target+total,wanted-total);
        if(count<0){if(errno==EINTR)continue;lastError=fileError();ret(0,5);return;}
        if(!count)break;
        total+=uint32_t(count);
    }
    // Reads that stop before the end of the file, for crash reports where the game
    // then walked data it did not get (MW intro cinematics on a Moto g54, U2 0x5811C0).
    // Reading past the end, which the games do all the time, is not logged.
    struct stat status{};
    if(total<wanted&&!fstat(fd,&status)&&start>=0&&total<uint64_t(status.st_size>start?status.st_size-start:0)){static unsigned logged=0;
        if(++logged<=24){char link[64],name[512]={};std::snprintf(link,sizeof link,"/proc/self/fd/%d",fd);
            ssize_t length=::readlink(link,name,sizeof name-1);const char* base=length>0?std::strrchr(name,'/'):nullptr;
            NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"NFSU2","Guest ReadFile short: %s wanted %u at %lld, got %u, file size %lld",
                base?base+1:"?",unsigned(wanted),(long long)start,unsigned(total),(long long)status.st_size);}}
    crashReport.read(handleId,static_cast<long long>(start),wanted,total);
    if(outVa)write32(outVa,total);ret(1,5);
}
void writeFile(){
    if(arg(4))throw GuestStop("Overlapped WriteFile pending");
    if(!arg(3)||!memory->writable(arg(3),4)){lastError=87;ret(0,5);return;}write32(arg(3),0);
    auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(0,5);return;}
    if(!memory->readable(arg(1),arg(2))){lastError=1784;ret(0,5);return;}
    auto* source=static_cast<const uint8_t*>(ptr(arg(1),arg(2)));uint32_t total=0;
    while(total<arg(2)){
        ssize_t count=::write(file->second.fd,source+total,arg(2)-total);
        if(count<0){if(errno==EINTR)continue;lastError=fileError();ret(0,5);return;}
        total+=uint32_t(count);
    }
    write32(arg(3),total);ret(1,5);
}
void flushFileBuffers(){auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(0,1);return;}
    int result;do{result=::fsync(file->second.fd);}while(result&&errno==EINTR);if(result){lastError=fileError();ret(0,1);return;}ret(1,1);
}
void setEndOfFile(){auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(0,1);return;}
    auto position=::lseek(file->second.fd,0,SEEK_CUR);if(position<0||::ftruncate(file->second.fd,position)){lastError=fileError();ret(0,1);return;}ret(1,1);
}
void fileSize(){
    auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(UINT32_MAX,2);return;}
    uint64_t size=0;
    if(file->second.shared){size=static_cast<uint64_t>(std::max<long long>(0,file->second.shared->size));}
    else{struct stat status{};if(fstat(file->second.fd,&status)){lastError=fileError();ret(UINT32_MAX,2);return;}size=status.st_size;}
    if(arg(1))write32(arg(1),size>>32);lastError=0;ret(size,2);
}
void fileAttributes(){auto path=gamePath(guestString(arg(0)));struct stat status{};if(discCheckSwitch(path)){ret(0x20,1);return;}if(stat(path.c_str(),&status)){lastError=fileError();ret(UINT32_MAX,1);return;}ret(S_ISDIR(status.st_mode)?0x10:0x20,1);}
void setFilePointer(){
    auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(UINT32_MAX,4);return;}
    uint32_t method=arg(3),high=arg(2);if(method>2){lastError=87;ret(UINT32_MAX,4);return;}
    int64_t distance=int32_t(arg(1));if(high){uint64_t bits=(uint64_t(read32(high))<<32)|arg(1);std::memcpy(&distance,&bits,8);}
    if(file->second.shared){
        int64_t base=method==0?0:method==1?file->second.offset:file->second.shared->size;
        int64_t result=0;
        if(__builtin_add_overflow(base,distance,&result)||result<0){lastError=131;ret(UINT32_MAX,4);return;}
        if(!high&&uint64_t(result)>UINT32_MAX){lastError=87;ret(UINT32_MAX,4);return;}
        file->second.offset=result;
        if(high)write32(high,uint64_t(result)>>32);lastError=0;ret(uint32_t(result),4);return;
    }
    off_t result=::lseek(file->second.fd,off_t(distance),method==0?SEEK_SET:method==1?SEEK_CUR:SEEK_END);
    if(result<0){lastError=errno==EINVAL?131:fileError();ret(UINT32_MAX,4);return;}
    if(!high&&uint64_t(result)>UINT32_MAX){lastError=87;ret(UINT32_MAX,4);return;}
    if(high)write32(high,uint64_t(result)>>32);lastError=0;ret(uint32_t(result),4);
}
// Keep Windows profile folders alongside the user's game data on Android.
void shellFolderPath(){
    uint32_t folder=arg(1),out=arg(4);if(!out||!memory->writable(out,260)){ret(0x80070057u,5);return;}
    *static_cast<char*>(ptr(out,1))=0;
    if(arg(2)||arg(3)>1||(folder&~0xc0ffu)){ret(0x80070057u,5);return;}
    std::string suffix;switch(folder&0xff){case 0x1c:suffix="AppData\\Local";break;case 0x1a:suffix="AppData\\Roaming";break;case 5:suffix="Documents";break;default:ret(0x80070057u,5);return;}
    std::string logical="C:\\nfsu2\\"+suffix;auto path=gamePath(logical);std::error_code error;
    if(folder&0x8000)std::filesystem::create_directories(path,error);
    if(error){ret(0x80070005u,5);return;}
    if(!(folder&0x4000)&&!std::filesystem::is_directory(path,error)){ret(0x80070003u,5);return;}
    std::memcpy(ptr(out,logical.size()+1),logical.c_str(),logical.size()+1);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","Guest profile folder %s",logical.c_str());ret(0,5);
}
struct GuestFileSearch {std::vector<std::filesystem::path> paths;size_t next=0;};
std::map<uint32_t,GuestFileSearch> fileSearches;uint32_t nextSearchHandle=0xf0070000;
void shutdownGuestFiles(){
    for(auto& [handle,file]:fileHandles){(void)handle;if(!file.shared&&file.fd>=0)::close(file.fd);}
    fileHandles.clear();
    fileSearches.clear();
    readOnlyFileCache.clear();
    guestFileOpenLogs.clear();
    cachedRootSource.clear();
    cachedCanonicalRoot.clear();
}
bool filePatternMatches(std::string pattern,std::string name){
    pattern=lower(pattern);name=lower(name);if(pattern=="*.*")pattern="*";
    size_t p=0,n=0,star=std::string::npos,retry=0;
    while(n<name.size()){
        if(p<pattern.size()&&(pattern[p]=='?'||pattern[p]==name[n])){++p;++n;}
        else if(p<pattern.size()&&pattern[p]=='*'){star=p++;retry=n;}
        else if(star!=std::string::npos){p=star+1;n=++retry;}else return false;
    }while(p<pattern.size()&&pattern[p]=='*')++p;return p==pattern.size();
}
int64_t guestFileSeconds(int64_t seconds){return std::clamp<int64_t>(seconds,2*86400,0x7fffffffll-2*86400);}
bool writeFindData(uint32_t out,const std::filesystem::path& path){
    if(!out||!memory->writable(out,320)){lastError=87;return false;}
    struct stat status{};if(::stat(path.c_str(),&status)){lastError=fileError();return false;}
    auto name=path.filename().string();if(name.size()>=260){lastError=206;return false;}
    std::memset(ptr(out,320),0,320);write32(out,S_ISDIR(status.st_mode)?0x10:0x20);
    // The C runtime of the games turns a date outside 1970-2038, in local time, into -1 and
    // then into a null pointer (U2 0x6FC2CF, listing saves). Files copied without a date
    // carry 1970-01-01 UTC, which is 1969 in the Americas.
    auto time=[&](uint32_t offset,int64_t seconds){seconds=guestFileSeconds(seconds);uint64_t ticks=(seconds+11644473600ll)*10000000ull;std::memcpy(ptr(out+offset,8),&ticks,8);};
    time(4,status.st_ctime);time(12,status.st_atime);time(20,status.st_mtime);
    uint64_t size=S_ISDIR(status.st_mode)?0:uint64_t(status.st_size);write32(out+28,size>>32);write32(out+32,uint32_t(size));
    std::memcpy(ptr(out+44,name.size()+1),name.c_str(),name.size()+1);return true;
}
void findFirstFile(){
    auto requested=guestString(arg(0));std::replace(requested.begin(),requested.end(),'\\','/');
    if(requested.empty()||requested.back()=='/'){lastError=123;ret(UINT32_MAX,2);return;}
    auto separator=requested.find_last_of('/');auto pattern=requested.substr(separator==std::string::npos?0:separator+1);
    auto directory=gamePath(separator==std::string::npos?".":requested.substr(0,separator));
    std::error_code error;GuestFileSearch search;
    if(std::filesystem::is_directory(directory,error))for(const char* dot:{".",".."})if(filePatternMatches(pattern,dot))search.paths.push_back(directory/dot);
    for(auto& entry:std::filesystem::directory_iterator(directory,error)){
        if(!filePatternMatches(pattern,entry.path().filename().string()))continue;
        // Apply the same containment check used for ordinary file opens.
        auto logical="C:/nfsu2/"+entry.path().lexically_relative(canonicalGameRoot()).string();
        gamePath(logical);search.paths.push_back(entry.path());
    }
    if(error){lastError=error==std::errc::no_such_file_or_directory?3:5;ret(UINT32_MAX,2);return;}
    if(search.paths.empty()){lastError=2;ret(UINT32_MAX,2);return;}
    std::sort(search.paths.begin(),search.paths.end());
    if(!writeFindData(arg(1),search.paths.front())){ret(UINT32_MAX,2);return;}
    search.next=1;uint32_t handle=nextSearchHandle++;fileSearches.emplace(handle,std::move(search));ret(handle,2);
}
void findNextFile(){auto found=fileSearches.find(arg(0));if(found==fileSearches.end()){lastError=6;ret(0,2);return;}
    auto& search=found->second;if(search.next==search.paths.size()){lastError=18;ret(0,2);return;}
    if(!writeFindData(arg(1),search.paths[search.next])){ret(0,2);return;}++search.next;ret(1,2);
}
void findClose(){if(!fileSearches.erase(arg(0))){lastError=6;ret(0,1);return;}ret(1,1);}
void createDirectory(){if(arg(1))throw GuestStop("CreateDirectory security attributes pending");invalidateReadOnlyFileCache();auto path=gamePath(guestString(arg(0)),false);
    if(::mkdir(path.c_str(),0700)){lastError=errno==EEXIST?183:fileError();ret(0,2);return;}ret(1,2);
}
void fullPathName(){
    auto requested=guestString(arg(0));if(requested.empty()){lastError=123;ret(0,4);return;}
    auto path=gamePath(requested,false);auto relative=path.lexically_relative(canonicalGameRoot()).string();
    std::string logical="C:\\nfsu2";if(relative!="."&&!relative.empty())logical+="\\"+relative;
    std::replace(logical.begin(),logical.end(),'/','\\');if(requested.back()=='/'||requested.back()=='\\')logical+='\\';
    uint32_t capacity=arg(1),out=arg(2),part=arg(3);if(capacity<=logical.size()){ret(uint32_t(logical.size()+1),4);return;}
    if(!out||!memory->writable(out,logical.size()+1)||(part&&!memory->writable(part,4))){lastError=87;ret(0,4);return;}
    std::memcpy(ptr(out,logical.size()+1),logical.c_str(),logical.size()+1);
    if(part)write32(part,logical.back()=='\\'?0:out+uint32_t(logical.find_last_of('\\')+1));ret(uint32_t(logical.size()),4);
}
// DeleteFileA / MoveFileA inside the game folder (gamePath refuses anything outside it).
void deleteFile(){
    invalidateReadOnlyFileCache();
    auto path=gamePath(guestString(arg(0)),false);
    if(::unlink(path.c_str())){lastError=fileError();ret(0,1);return;}
    lastError=0;ret(1,1);
}
void removeDirectory(){
    invalidateReadOnlyFileCache();
    auto path=gamePath(guestString(arg(0)),false);
    if(::rmdir(path.c_str())){lastError=errno==ENOTEMPTY||errno==EEXIST?145:fileError();ret(0,1);return;}  // ERROR_DIR_NOT_EMPTY
    lastError=0;ret(1,1);
}
void moveFile(){
    invalidateReadOnlyFileCache();
    auto from=gamePath(guestString(arg(0)),false),to=gamePath(guestString(arg(1)),false);
    struct stat status{};if(!::stat(to.c_str(),&status)){lastError=183;ret(0,2);return;}  // ERROR_ALREADY_EXISTS
    if(::rename(from.c_str(),to.c_str())){lastError=fileError();ret(0,2);return;}
    lastError=0;ret(1,2);
}
// GetFileTime(handle, creation, access, write): FILETIME is 100 ns ticks since 1601.
void fileTime(){
    auto file=fileHandles.find(arg(0));
    if(file==fileHandles.end()){lastError=6;ret(0,4);return;}
    timespec mtim{},atim{};
    if(file->second.shared){mtim=file->second.shared->mtim;atim=file->second.shared->atim;}
    else{struct stat status{};if(fstat(file->second.fd,&status)){lastError=fileError();ret(0,4);return;}mtim=status.st_mtim;atim=status.st_atim;}
    auto ticks=[](const timespec& time){return uint64_t(guestFileSeconds(time.tv_sec))*10000000ull+uint64_t(time.tv_nsec)/100u+116444736000000000ull;};
    uint64_t values[3]={ticks(mtim),ticks(atim),ticks(mtim)};  // no creation time: use the last write
    for(unsigned i=0;i<3;++i)if(arg(1+i))std::memcpy(ptr(arg(1+i),8),&values[i],8);
    lastError=0;ret(1,4);
}
const std::map<std::string,recomp_func_t> fileFunctions={
    {"GetFileTime",fileTime},{"DeleteFileA",deleteFile},{"RemoveDirectoryA",removeDirectory},{"MoveFileA",moveFile},
    {"GetFullPathNameA",fullPathName},{"WriteFile",writeFile},{"FlushFileBuffers",flushFileBuffers},{"SetEndOfFile",setEndOfFile},
    {"FindFirstFileA",findFirstFile},{"FindNextFileA",findNextFile},{"FindClose",findClose},{"CreateDirectoryA",createDirectory},
    {"SetFilePointer",setFilePointer},
    {"GetLogicalDrives",logicalDrives},{"GetDriveTypeA",driveType},
    {"GetLongPathNameA",longPath},{"CreateFileA",createFile},{"ReadFile",readFile},{"GetFileSize",fileSize},{"GetFileAttributesA",fileAttributes}
};
