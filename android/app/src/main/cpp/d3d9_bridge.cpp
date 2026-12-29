#include "d3d9_bridge.h"
#include "runtime_log.h"
#include "dxt_shadow.h"
#include "vertex_formats.h"
#include <d3d9.h>
#include <algorithm>
#include <map>
#include <type_traits>
#include <unordered_map>
#include <cstring>
#include <stdexcept>
#ifdef __ANDROID__
#include <android/native_window.h>
#endif
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdlib>

extern "C" IDirect3D9* Direct3DCreate9(UINT sdk);
extern "C" void dxvkAndroidSetWindow(ANativeWindow* window);
extern "C" HWND dxvkAndroidGetWindowHandle();
extern "C" void dxvkAndroidSetRenderSize(uint32_t width,uint32_t height);
void setD3D9RenderSize(unsigned width,unsigned height){dxvkAndroidSetRenderSize(width,height);}
#ifndef __ANDROID__
extern "C" ANativeWindow* dxvkCreateTestWindow();
extern "C" void dxvkDestroyTestWindow(ANativeWindow* window);
#endif
namespace {
constexpr uint32_t methodBase=0x7e000000;
enum class Kind:uint32_t {D3D9=1,Device=2,Texture=3,Cube=4,Surface=5,VertexBuffer=6,IndexBuffer=7,
    VertexShader=8,PixelShader=9,Declaration=10,StateBlock=11,Query=12,SwapChain=13,VolumeTexture=14,Volume=15};
struct Object {IUnknown* native;Kind kind;uint32_t references=1;CompressedView compressed;uint32_t parent=0;uint32_t children=0;};
std::unordered_map<uint32_t,Object> objects;
// Element pointers of an unordered_map survive rehashing; only erasing an object
// invalidates them, so retireGuestObject/shutdown clear matching slots.
struct ObjectCacheEntry {uint32_t address=0;Object* object=nullptr;};
constexpr uint32_t kObjectCacheSize=8192u;
ObjectCacheEntry objectCache[kObjectCacheSize]{};
uint32_t objectCacheSlot(uint32_t address){return ((address>>4)*2654435761u)>>19;}
void clearObjectCache(){std::fill(std::begin(objectCache),std::end(objectCache),ObjectCacheEntry{});}
Object* findObject(uint32_t address){
    if(!address)return nullptr;
    auto& slot=objectCache[objectCacheSlot(address)];
    if(slot.address==address&&slot.object)return slot.object;
    auto found=objects.find(address);if(found==objects.end())return nullptr;
    slot.address=address;slot.object=&found->second;return slot.object;
}
std::unordered_map<IUnknown*,uint32_t> addresses;
void* guestBase;
uint32_t (*allocateGuest)(uint32_t);
void (*freeGuest)(uint32_t);
std::atomic<ANativeWindow*> hostWindow{nullptr};
std::atomic<bool> surfaceRequested{false},surfaceAvailable{false};
void* pointer(uint32_t address){return address?static_cast<uint8_t*>(guestBase)+address:nullptr;}
void write(uint32_t address,uint32_t value){if(!address)throw std::runtime_error("Null D3D9 output");std::memcpy(pointer(address),&value,4);}
bool guestCountedKind(Kind kind){return kind==Kind::Texture||kind==Kind::Cube||kind==Kind::VertexBuffer||kind==Kind::IndexBuffer;}
struct DeviceStateCache {
    IDirect3DDevice9* device=nullptr;
    uint32_t deviceGuest=0;
    bool recording=false;
    uint32_t renderState[256]{};
    uint8_t renderStateValid[256]{};
    uint32_t samplerState[16][16]{};
    uint8_t samplerStateValid[16][16]{};
    uint32_t tss[8][36]{};
    uint8_t tssValid[8][36]{};
    uint32_t texture[16]{};
    uint8_t textureValid[16]{};
    struct Stream { uint32_t vb,offset,stride; uint8_t valid; } streams[16]{};
    uint32_t indices=0,vertexDecl=0,vertexShader=0,pixelShader=0;
    bool indicesValid=false,vertexDeclValid=false,vertexShaderValid=false,pixelShaderValid=false;
    void invalidateAll(IDirect3DDevice9* dev,uint32_t guest){
        device=dev;deviceGuest=guest;recording=false;
        std::memset(renderStateValid,0,sizeof(renderStateValid));
        std::memset(samplerStateValid,0,sizeof(samplerStateValid));
        std::memset(tssValid,0,sizeof(tssValid));
        std::memset(textureValid,0,sizeof(textureValid));
        std::memset(streams,0,sizeof(streams));
        indices=vertexDecl=vertexShader=pixelShader=0;
        indicesValid=vertexDeclValid=vertexShaderValid=pixelShaderValid=false;
    }
    void onRetireHandle(uint32_t handle){
        if(!handle)return;
        if(handle==deviceGuest){invalidateAll(nullptr,0);return;}
        for(unsigned i=0;i<16;++i){
            if(textureValid[i]&&texture[i]==handle){texture[i]=0;textureValid[i]=0;}
            if(streams[i].valid&&streams[i].vb==handle){streams[i].vb=0;streams[i].offset=0;streams[i].stride=0;streams[i].valid=0;}
        }
        if(indicesValid&&indices==handle){indices=0;indicesValid=false;}
        if(vertexDeclValid&&vertexDecl==handle){vertexDecl=0;vertexDeclValid=false;}
        if(vertexShaderValid&&vertexShader==handle){vertexShader=0;vertexShaderValid=false;}
        if(pixelShaderValid&&pixelShader==handle){pixelShader=0;pixelShaderValid=false;}
    }
};
DeviceStateCache stateCache;
uint32_t wrap(IUnknown* native,Kind kind){
    if(!native)return 0;auto previous=addresses.find(native);if(previous!=addresses.end()){
        // Textures and buffers hold one native reference per live wrapper (see dispatch).
        auto& known=objects.at(previous->second);if(guestCountedKind(known.kind)&&known.references)native->Release();
        ++known.references;return previous->second;}
    static constexpr uint32_t sizes[]={0,17,119,22,22,17,14,14,5,5,5,6,8,10,22,11};
    uint32_t count=sizes[static_cast<uint32_t>(kind)];
    uint32_t table=allocateGuest(count*4),object=allocateGuest(4);
    for(uint32_t i=0;i<count;++i)write(table+i*4,methodBase+static_cast<uint32_t>(kind)*4096+i*16);
    write(object,table);auto [inserted,ok]=objects.emplace(object,Object{native,kind});(void)ok;addresses.emplace(native,object);
    {auto& slot=objectCache[objectCacheSlot(object)];slot.address=object;slot.object=&inserted->second;}
    if(kind==Kind::Device)stateCache.invalidateAll(static_cast<IDirect3DDevice9*>(native),object);
    return object;
}
// The guest handle's kind decides the interface: D3D9 interfaces form single
// inheritance chains from IUnknown, so once the kind matches, static_cast is
// exact. dynamic_cast on every SetTexture/SetStreamSource cost ~3% of a race.
template<class T>bool kindMatches(Kind kind){
    if constexpr(std::is_same_v<T,IDirect3DSurface9>)return kind==Kind::Surface;
    else if constexpr(std::is_same_v<T,IDirect3DBaseTexture9>)return kind==Kind::Texture||kind==Kind::Cube||kind==Kind::VolumeTexture;
    else if constexpr(std::is_same_v<T,IDirect3DTexture9>)return kind==Kind::Texture;
    else if constexpr(std::is_same_v<T,IDirect3DCubeTexture9>)return kind==Kind::Cube;
    else if constexpr(std::is_same_v<T,IDirect3DVertexBuffer9>)return kind==Kind::VertexBuffer;
    else if constexpr(std::is_same_v<T,IDirect3DIndexBuffer9>)return kind==Kind::IndexBuffer;
    else if constexpr(std::is_same_v<T,IDirect3DVertexShader9>)return kind==Kind::VertexShader;
    else if constexpr(std::is_same_v<T,IDirect3DPixelShader9>)return kind==Kind::PixelShader;
    else if constexpr(std::is_same_v<T,IDirect3DVertexDeclaration9>)return kind==Kind::Declaration;
    else return false;
}
template<class T>T* nativeObject(uint32_t address){
    if(!address)return nullptr;Object* entry=findObject(address);if(!entry)throw std::runtime_error("Invalid D3D9 resource handle");
    if(kindMatches<T>(entry->kind))return static_cast<T*>(entry->native);
    auto native=dynamic_cast<T*>(entry->native);if(!native)throw std::runtime_error("D3D9 resource interface mismatch");return native;
}
template<class T>bool tryFastNativeObject(uint32_t address,T*& out){
    if(!address){out=nullptr;return true;}
    Object* entry=findObject(address);
    if(entry&&kindMatches<T>(entry->kind)){out=static_cast<T*>(entry->native);return true;}
    return false;
}
uint32_t wrapTexture(IDirect3DBaseTexture9* texture){if(!texture)return 0;switch(texture->GetType()){case D3DRTYPE_TEXTURE:return wrap(texture,Kind::Texture);case D3DRTYPE_CUBETEXTURE:return wrap(texture,Kind::Cube);case D3DRTYPE_VOLUMETEXTURE:return wrap(texture,Kind::VolumeTexture);default:throw std::runtime_error("Unknown D3D9 base texture type");}}
void retireGuestObject(uint32_t address){
    stateCache.onRetireHandle(address);
    auto& slot=objectCache[objectCacheSlot(address)];
    if(slot.address==address){slot.address=0;slot.object=nullptr;}
    auto found=objects.find(address);if(found==objects.end())return;
    uint32_t table;std::memcpy(&table,pointer(address),4);
    freeGuest(table);freeGuest(address);addresses.erase(found->second.native);objects.erase(found);
}
void attachTextureSurface(uint32_t texture,uint32_t surface){
    if(!surface)return;
    auto& child=objects.at(surface);
    if(!child.parent){child.parent=texture;++objects.at(texture).children;}
    else if(child.parent!=texture)throw std::runtime_error("D3D9 subresource changed parent");
}
// Underground 2 copies its initial depth surface from 0x870854 into the first
// render surface descriptor at 0x86e774, then releases both on device Reset.
// The copy does not call AddRef, so account for that owned descriptor here.
void retainInitialDepthDescriptor(uint32_t outputAddress,uint32_t surfaceAddress){
    if(outputAddress!=0x870854||!surfaceAddress)return;
    auto& surface=objects.at(surfaceAddress);surface.native->AddRef();++surface.references;
}
float floatValue(uint32_t bits){float value;std::memcpy(&value,&bits,4);return value;}
uint32_t floatBits(float value){uint32_t bits;std::memcpy(&bits,&value,4);return bits;}
CompressedView compressionView(uint32_t address){Object* entry=findObject(address);return entry?entry->compressed:CompressedView{};}
// DXVK lets the CPU run at most BackBufferCount+1 frames ahead of the GPU.
// Fewer back buffers (the game's request is logged) serialise a CPU-heavy frame
// with its GPU work (Present waited 7-10 ms with the GPU 67% busy). Two
// back buffers allow DXVK's default latency of 3; the game only ever reads
// back buffer 0, so the extra buffers are invisible to it.
// Launcher "Sincronía CPU/GPU": 2 (default) or 1 for the lowest input latency.
std::atomic<uint32_t> configuredBackBuffers{2};
// Launcher "Texturas comprimidas: convertir en CPU": DXT decoded to RGBA8 even when the
// driver reports BC support, for drivers whose BC sampling is broken.
std::atomic<bool> forceCpuTextures{false};
uint32_t hostBackBufferCount(uint32_t requested){
    uint32_t count=std::max(requested,configuredBackBuffers.load());
    static bool logged=false;
    if(!logged){logged=true;NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","D3D9 game back buffers %u -> host %u",requested,count);}
    return count;
}
D3DPRESENT_PARAMETERS presentation(uint32_t address){
    auto p=static_cast<const uint32_t*>(pointer(address));if(!p)throw std::runtime_error("Null D3D9 presentation parameters");
    D3DPRESENT_PARAMETERS result{};result.BackBufferWidth=p[0];result.BackBufferHeight=p[1];result.BackBufferFormat=static_cast<D3DFORMAT>(p[2]);result.BackBufferCount=hostBackBufferCount(p[3]);
    result.MultiSampleType=static_cast<D3DMULTISAMPLE_TYPE>(p[4]);result.MultiSampleQuality=p[5];result.SwapEffect=static_cast<D3DSWAPEFFECT>(p[6]);result.hDeviceWindow=dxvkAndroidGetWindowHandle();
    result.Windowed=p[8];result.EnableAutoDepthStencil=p[9];result.AutoDepthStencilFormat=static_cast<D3DFORMAT>(p[10]);result.Flags=p[11];result.FullScreen_RefreshRateInHz=p[12];result.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;return result;
}
#include "d3d9_locks.inc"
bool compressedFormat(D3DFORMAT format){return format>=D3DFMT_DXT1&&format<=D3DFMT_DXT5;}
struct FormatSupportEntry {IDirect3DDevice9* device;D3DFORMAT format;DWORD usage;D3DRESOURCETYPE type;bool supported;};
std::vector<FormatSupportEntry> formatSupportCache;
D3DFORMAT nativeTextureFormat(IDirect3DDevice9* device,D3DFORMAT format,DWORD usage,D3DRESOURCETYPE type){
    if(!compressedFormat(format)||(usage&(D3DUSAGE_RENDERTARGET|D3DUSAGE_DEPTHSTENCIL)))return format;
    if(forceCpuTextures.load())return D3DFMT_A8B8G8R8;
    for(const auto& entry:formatSupportCache)
        if(entry.device==device&&entry.format==format&&entry.usage==usage&&entry.type==type)
            return entry.supported?format:D3DFMT_A8B8G8R8;
    IDirect3D9* d3d=nullptr;D3DDEVICE_CREATION_PARAMETERS parameters{};D3DDISPLAYMODE mode{};
    if(FAILED(device->GetDirect3D(&d3d)))return format;
    device->GetCreationParameters(&parameters);d3d->GetAdapterDisplayMode(parameters.AdapterOrdinal,&mode);
    HRESULT supported=d3d->CheckDeviceFormat(parameters.AdapterOrdinal,parameters.DeviceType,mode.Format,usage,type,format);d3d->Release();
    bool ok=SUCCEEDED(supported);
    formatSupportCache.push_back({device,format,usage,type,ok});
    return ok?format:D3DFMT_A8B8G8R8;
}
void describeOriginal(uint32_t address,D3DSURFACE_DESC* desc){auto view=compressionView(address);if(view.texture&&desc)desc->Format=static_cast<D3DFORMAT>(view.texture->format);}
}
void setD3D9Compatibility(bool cpuTextures,unsigned backBuffers){
    forceCpuTextures=cpuTextures;configuredBackBuffers=backBuffers<1?1u:backBuffers>3?3u:backBuffers;
}
void configureD3D9Bridge(void* base,uint32_t (*allocator)(uint32_t),void (*deallocator)(uint32_t)){
    guestBase=base;allocateGuest=allocator;freeGuest=deallocator;
#ifdef __ANDROID__
    // android_main provides a writable private cache before creating DXVK.
    // Other bring-up callers can still run without a writable working directory.
    if(!std::getenv("DXVK_STATE_CACHE_PATH"))setenv("DXVK_STATE_CACHE","0",1);
    setenv("DXVK_LOG_PATH","none",1);
#endif
#ifndef __ANDROID__
    if(std::getenv("NFS_D3D9_TEST_DISPLAY")){auto window=dxvkCreateTestWindow();if(!window)throw std::runtime_error("Xlib test display unavailable");setD3D9HostWindow(window);acknowledgeD3D9Surface(true);}
#endif
}
void shutdownD3D9Bridge(){
    stateCache.invalidateAll(nullptr,0);
    for(auto& lock:resourceLocks)freeGuest(lock.second.guest);resourceLocks.clear();
    clearLockPool();
    formatSupportCache.clear();
    clearObjectCache();
    for(uint32_t kind=15;kind;--kind)for(auto it=objects.begin();it!=objects.end();){
        if(static_cast<uint32_t>(it->second.kind)!=kind){++it;continue;}
        auto object=it->second;
        uint32_t nativeReleases=guestCountedKind(object.kind)?(object.references?1u:0u):object.references;
        for(uint32_t n=0;n<nativeReleases;++n)object.native->Release();
        uint32_t table;std::memcpy(&table,pointer(it->first),4);freeGuest(table);freeGuest(it->first);addresses.erase(object.native);it=objects.erase(it);
    }
    clearObjectCache();
    surfaceRequested=false;surfaceAvailable=false;
#ifndef __ANDROID__
    if(std::getenv("NFS_D3D9_TEST_DISPLAY")){auto window=hostWindow.load();setD3D9HostWindow(nullptr);dxvkDestroyTestWindow(window);}
#endif
}
void setD3D9HostWindow(ANativeWindow* window){hostWindow=window;dxvkAndroidSetWindow(window);}
bool d3d9RequestsSurface(){return surfaceRequested;}
void acknowledgeD3D9Surface(bool available){surfaceAvailable=available;}
uint32_t createGuestD3D9(uint32_t sdk){
    auto native=Direct3DCreate9(sdk);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","DXVK native Direct3DCreate9 sdk=%u",sdk);
    return wrap(native,Kind::D3D9);
}
// Logs each vertex declaration type the first time the game uses it, flagging the
// ones this GPU cannot fetch (see vertex_formats.h): the evidence for stretched geometry.
void noteVertexDeclaration(const D3DVERTEXELEMENT9* elements){
    static bool seen[32]{};
    for(unsigned i=0;elements&&i<64&&elements[i].Stream!=0xff;++i){
        unsigned type=elements[i].Type;
        if(type>=32||seen[type])continue;
        seen[type]=true;
        const char* name="?";for(auto& entry:kD3DVertexFormats)if(entry.type==type)name=entry.name;
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","D3D9 game vertex type %s (usage %u)",name,unsigned(elements[i].Usage));
    }
}
// Set when DXVK could not rebuild the swap chain in Reset. DXVK's TestCooperativeLevel
// always reports D3D_OK, so the game would keep drawing on the half-reset device and
// crash (null dereference, Mali reports); until a Reset succeeds the device reads as
// lost and needing a reset, which the game handles as on Windows.
bool deviceResetPending=false;
uint64_t tryDispatchGuestD3D9Fast(uint32_t token,const uint32_t* args){
    uint32_t kind=(token-methodBase)/4096,method=((token-methodBase)%4096)/16;
    if(__builtin_expect(kind==2&&args[0]==stateCache.deviceGuest&&stateCache.device!=nullptr&&!stateCache.recording,1)){
        auto device=stateCache.device;
        switch(method){
        case 57:{uint32_t s=args[1],v=args[2];
            if(__builtin_expect(s<256u&&(s>=D3DRS_ZENABLE||s==0),1)){
                if(__builtin_expect(stateCache.renderStateValid[s]&&stateCache.renderState[s]==v,1))return packD3D9Fast(D3D_OK,3);
                HRESULT hr=device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(s),static_cast<DWORD>(v));
                if(SUCCEEDED(hr)){stateCache.renderState[s]=v;stateCache.renderStateValid[s]=1;}
                return packD3D9Fast(static_cast<uint32_t>(hr),3);
            }
            return 0;}
        case 69:{uint32_t smp=args[1],type=args[2],v=args[3];
            if(__builtin_expect(smp<16u&&type>=1u&&type<=13u,1)){
                if(__builtin_expect(stateCache.samplerStateValid[smp][type]&&stateCache.samplerState[smp][type]==v,1))return packD3D9Fast(D3D_OK,4);
                HRESULT hr=device->SetSamplerState(static_cast<DWORD>(smp),static_cast<D3DSAMPLERSTATETYPE>(type),static_cast<DWORD>(v));
                if(SUCCEEDED(hr)){stateCache.samplerState[smp][type]=v;stateCache.samplerStateValid[smp][type]=1;}
                return packD3D9Fast(static_cast<uint32_t>(hr),4);
            }
            return 0;}
        case 67:{uint32_t stg=args[1],type=args[2],v=args[3];
            if(__builtin_expect(stg<8u&&type>=1u&&type<=32u,1)){
                if(__builtin_expect(stateCache.tssValid[stg][type]&&stateCache.tss[stg][type]==v,1))return packD3D9Fast(D3D_OK,4);
                HRESULT hr=device->SetTextureStageState(static_cast<DWORD>(stg),static_cast<D3DTEXTURESTAGESTATETYPE>(type),static_cast<DWORD>(v));
                if(SUCCEEDED(hr)){stateCache.tss[stg][type]=v;stateCache.tssValid[stg][type]=1;}
                return packD3D9Fast(static_cast<uint32_t>(hr),4);
            }
            return 0;}
        case 65:{uint32_t stg=args[1],tex=args[2];
            if(__builtin_expect(stg<16u,1)){
                if(__builtin_expect(stateCache.textureValid[stg]&&stateCache.texture[stg]==tex,1))return packD3D9Fast(D3D_OK,3);
                IDirect3DBaseTexture9* obj=nullptr;
                if(!tryFastNativeObject(tex,obj))return 0;
                HRESULT hr=device->SetTexture(static_cast<DWORD>(stg),obj);
                if(SUCCEEDED(hr)){stateCache.texture[stg]=tex;stateCache.textureValid[stg]=1;}
                return packD3D9Fast(static_cast<uint32_t>(hr),3);
            }
            return 0;}
        case 100:{uint32_t st=args[1],vb=args[2],off=args[3],stride=args[4];
            if(__builtin_expect(st<16u,1)){
                auto& c=stateCache.streams[st];
                if(__builtin_expect(c.valid&&c.vb==vb&&(vb==0||(c.offset==off&&c.stride==stride)),1))return packD3D9Fast(D3D_OK,5);
                IDirect3DVertexBuffer9* obj=nullptr;
                if(!tryFastNativeObject(vb,obj))return 0;
                HRESULT hr=device->SetStreamSource(static_cast<UINT>(st),obj,static_cast<UINT>(off),static_cast<UINT>(stride));
                if(SUCCEEDED(hr)){c.vb=vb;c.offset=off;c.stride=stride;c.valid=1;}
                return packD3D9Fast(static_cast<uint32_t>(hr),5);
            }
            return 0;}
        case 104:{uint32_t ib=args[1];
            if(__builtin_expect(stateCache.indicesValid&&stateCache.indices==ib,1))return packD3D9Fast(D3D_OK,2);
            IDirect3DIndexBuffer9* obj=nullptr;
            if(!tryFastNativeObject(ib,obj))return 0;
            HRESULT hr=device->SetIndices(obj);
            if(SUCCEEDED(hr)){stateCache.indices=ib;stateCache.indicesValid=true;}
            return packD3D9Fast(static_cast<uint32_t>(hr),2);}
        case 87:{uint32_t decl=args[1];
            if(__builtin_expect(stateCache.vertexDeclValid&&stateCache.vertexDecl==decl,1))return packD3D9Fast(D3D_OK,2);
            IDirect3DVertexDeclaration9* obj=nullptr;
            if(!tryFastNativeObject(decl,obj))return 0;
            HRESULT hr=device->SetVertexDeclaration(obj);
            if(SUCCEEDED(hr)){stateCache.vertexDecl=decl;stateCache.vertexDeclValid=true;}
            return packD3D9Fast(static_cast<uint32_t>(hr),2);}
        case 92:{uint32_t vs=args[1];
            if(__builtin_expect(stateCache.vertexShaderValid&&stateCache.vertexShader==vs,1))return packD3D9Fast(D3D_OK,2);
            IDirect3DVertexShader9* obj=nullptr;
            if(!tryFastNativeObject(vs,obj))return 0;
            HRESULT hr=device->SetVertexShader(obj);
            if(SUCCEEDED(hr)){stateCache.vertexShader=vs;stateCache.vertexShaderValid=true;}
            return packD3D9Fast(static_cast<uint32_t>(hr),2);}
        case 107:{uint32_t ps=args[1];
            if(__builtin_expect(stateCache.pixelShaderValid&&stateCache.pixelShader==ps,1))return packD3D9Fast(D3D_OK,2);
            IDirect3DPixelShader9* obj=nullptr;
            if(!tryFastNativeObject(ps,obj))return 0;
            HRESULT hr=device->SetPixelShader(obj);
            if(SUCCEEDED(hr)){stateCache.pixelShader=ps;stateCache.pixelShaderValid=true;}
            return packD3D9Fast(static_cast<uint32_t>(hr),2);}
        case 81:
            return packD3D9Fast(static_cast<uint32_t>(device->DrawPrimitive(static_cast<D3DPRIMITIVETYPE>(args[1]),static_cast<UINT>(args[2]),static_cast<UINT>(args[3]))),4);
        case 82:
            return packD3D9Fast(static_cast<uint32_t>(device->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(args[1]),static_cast<INT>(args[2]),static_cast<UINT>(args[3]),static_cast<UINT>(args[4]),static_cast<UINT>(args[5]),static_cast<UINT>(args[6]))),7);
        case 94:
            return packD3D9Fast(static_cast<uint32_t>(device->SetVertexShaderConstantF(static_cast<UINT>(args[1]),static_cast<const float*>(pointer(args[2])),static_cast<UINT>(args[3]))),4);
        case 109:
            return packD3D9Fast(static_cast<uint32_t>(device->SetPixelShaderConstantF(static_cast<UINT>(args[1]),static_cast<const float*>(pointer(args[2])),static_cast<UINT>(args[3]))),4);
        case 44:
            return packD3D9Fast(static_cast<uint32_t>(device->SetTransform(static_cast<D3DTRANSFORMSTATETYPE>(args[1]),static_cast<const D3DMATRIX*>(pointer(args[2])))),3);
        case 47:
            return packD3D9Fast(static_cast<uint32_t>(device->SetViewport(static_cast<const D3DVIEWPORT9*>(pointer(args[1])))),2);
        default:return 0;
        }
    }
    if((kind==3||kind==4||kind==6||kind==7)&&(method==1||method==2)){
        Object* obj=findObject(args[0]);
        if(__builtin_expect(obj!=nullptr&&static_cast<uint32_t>(obj->kind)==kind,1)){
            if(method==1&&obj->references>0)return packD3D9Fast(++obj->references,1);
            if(method==2&&obj->references>1)return packD3D9Fast(--obj->references,1);
        }
    }
    return 0;
}
__attribute__((noinline))
uint32_t dispatchGuestD3D9Slow(uint32_t token,const uint32_t* args,uint32_t* argumentCount){
    uint32_t kind=(token-methodBase)/4096,method=((token-methodBase)%4096)/16;
    if(__builtin_expect(kind==2&&args[0]==stateCache.deviceGuest&&stateCache.device!=nullptr,1)){
        auto device=stateCache.device;
        if(__builtin_expect(!stateCache.recording,1)){
            switch(method){
            case 57:{*argumentCount=3;uint32_t s=args[1],v=args[2];
                if(__builtin_expect(s<256u&&(s>=D3DRS_ZENABLE||s==0),1)){
                    if(stateCache.renderStateValid[s]&&stateCache.renderState[s]==v)return D3D_OK;
                    HRESULT hr=device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(s),static_cast<DWORD>(v));
                    if(SUCCEEDED(hr)){stateCache.renderState[s]=v;stateCache.renderStateValid[s]=1;}
                    return hr;
                }
                return device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(s),static_cast<DWORD>(v));}
            case 69:{*argumentCount=4;uint32_t smp=args[1],type=args[2],v=args[3];
                if(__builtin_expect(smp<16u&&type>=1u&&type<=13u,1)){
                    if(stateCache.samplerStateValid[smp][type]&&stateCache.samplerState[smp][type]==v)return D3D_OK;
                    HRESULT hr=device->SetSamplerState(static_cast<DWORD>(smp),static_cast<D3DSAMPLERSTATETYPE>(type),static_cast<DWORD>(v));
                    if(SUCCEEDED(hr)){stateCache.samplerState[smp][type]=v;stateCache.samplerStateValid[smp][type]=1;}
                    return hr;
                }
                break;}
            case 67:{*argumentCount=4;uint32_t stg=args[1],type=args[2],v=args[3];
                if(__builtin_expect(stg<8u&&type>=1u&&type<=32u,1)){
                    if(stateCache.tssValid[stg][type]&&stateCache.tss[stg][type]==v)return D3D_OK;
                    HRESULT hr=device->SetTextureStageState(static_cast<DWORD>(stg),static_cast<D3DTEXTURESTAGESTATETYPE>(type),static_cast<DWORD>(v));
                    if(SUCCEEDED(hr)){stateCache.tss[stg][type]=v;stateCache.tssValid[stg][type]=1;}
                    return hr;
                }
                break;}
            case 65:{*argumentCount=3;uint32_t stg=args[1],tex=args[2];
                if(__builtin_expect(stg<16u,1)){
                    if(stateCache.textureValid[stg]&&stateCache.texture[stg]==tex)return D3D_OK;
                    HRESULT hr=device->SetTexture(static_cast<DWORD>(stg),nativeObject<IDirect3DBaseTexture9>(tex));
                    if(SUCCEEDED(hr)){stateCache.texture[stg]=tex;stateCache.textureValid[stg]=1;}
                    return hr;
                }
                break;}
            case 82:{*argumentCount=7;
                return device->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(args[1]),static_cast<INT>(args[2]),static_cast<UINT>(args[3]),static_cast<UINT>(args[4]),static_cast<UINT>(args[5]),static_cast<UINT>(args[6]));}
            case 100:{*argumentCount=5;uint32_t st=args[1],vb=args[2],off=args[3],stride=args[4];
                if(__builtin_expect(st<16u,1)){
                    auto& c=stateCache.streams[st];
                    if(c.valid&&c.vb==vb&&(vb==0||(c.offset==off&&c.stride==stride)))return D3D_OK;
                    HRESULT hr=device->SetStreamSource(static_cast<UINT>(st),nativeObject<IDirect3DVertexBuffer9>(vb),static_cast<UINT>(off),static_cast<UINT>(stride));
                    if(SUCCEEDED(hr)){c.vb=vb;c.offset=off;c.stride=stride;c.valid=1;}
                    return hr;
                }
                break;}
            case 104:{*argumentCount=2;uint32_t ib=args[1];
                if(stateCache.indicesValid&&stateCache.indices==ib)return D3D_OK;
                HRESULT hr=device->SetIndices(nativeObject<IDirect3DIndexBuffer9>(ib));
                if(SUCCEEDED(hr)){stateCache.indices=ib;stateCache.indicesValid=true;}
                return hr;}
            case 87:{*argumentCount=2;uint32_t decl=args[1];
                if(stateCache.vertexDeclValid&&stateCache.vertexDecl==decl)return D3D_OK;
                HRESULT hr=device->SetVertexDeclaration(nativeObject<IDirect3DVertexDeclaration9>(decl));
                if(SUCCEEDED(hr)){stateCache.vertexDecl=decl;stateCache.vertexDeclValid=true;}
                return hr;}
            case 92:{*argumentCount=2;uint32_t vs=args[1];
                if(stateCache.vertexShaderValid&&stateCache.vertexShader==vs)return D3D_OK;
                HRESULT hr=device->SetVertexShader(nativeObject<IDirect3DVertexShader9>(vs));
                if(SUCCEEDED(hr)){stateCache.vertexShader=vs;stateCache.vertexShaderValid=true;}
                return hr;}
            case 107:{*argumentCount=2;uint32_t ps=args[1];
                if(stateCache.pixelShaderValid&&stateCache.pixelShader==ps)return D3D_OK;
                HRESULT hr=device->SetPixelShader(nativeObject<IDirect3DPixelShader9>(ps));
                if(SUCCEEDED(hr)){stateCache.pixelShader=ps;stateCache.pixelShaderValid=true;}
                return hr;}
            case 89:{*argumentCount=2;stateCache.vertexDeclValid=false;return device->SetFVF(static_cast<DWORD>(args[1]));}
            case 83:{*argumentCount=5;stateCache.streams[0].valid=0;
                return device->DrawPrimitiveUP(static_cast<D3DPRIMITIVETYPE>(args[1]),static_cast<UINT>(args[2]),static_cast<const void*>(pointer(args[3])),static_cast<UINT>(args[4]));}
            case 84:{*argumentCount=9;stateCache.streams[0].valid=0;stateCache.indicesValid=false;
                return device->DrawIndexedPrimitiveUP(static_cast<D3DPRIMITIVETYPE>(args[1]),static_cast<UINT>(args[2]),static_cast<UINT>(args[3]),static_cast<UINT>(args[4]),static_cast<const void*>(pointer(args[5])),static_cast<D3DFORMAT>(args[6]),static_cast<const void*>(pointer(args[7])),static_cast<UINT>(args[8]));}
            case 60:{*argumentCount=1;HRESULT hr=device->BeginStateBlock();if(SUCCEEDED(hr))stateCache.recording=true;return hr;}
            default:break;
            }
        }else if(method==61){
            *argumentCount=2;IDirect3DStateBlock9* block=nullptr;
            HRESULT hr=device->EndStateBlock(args[1]?&block:nullptr);
            stateCache.recording=false;
            if(args[1])write(args[1],SUCCEEDED(hr)?wrap(block,Kind::StateBlock):0);
            return hr;
        }
    }
    Object* entry=findObject(args[0]);
    if(!entry||static_cast<uint32_t>(entry->kind)!=kind){
        NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"NFSU2","Invalid D3D9 COM call object=%08x token=%08x kind=%u method=%u actualKind=%u",args[0],token,kind,method,
            entry?static_cast<uint32_t>(entry->kind):0);
        throw std::runtime_error("Invalid guest D3D9 COM object");
    }
    auto object=entry->native;
    // Textures, cubes and buffers own exactly one native reference while the
    // guest wrapper is alive, so the game's per-draw AddRef/Release pairs stay
    // in the wrapper (they were among the costliest bridge methods in races).
    const bool guestCounted=guestCountedKind(entry->kind);
    if(guestCounted){
        if(method==1){*argumentCount=1;if(!entry->references)object->AddRef();return ++entry->references;}
        if(method==2&&entry->references>1){*argumentCount=1;return --entry->references;}
    }
    // Android may replace ANativeWindow after backgrounding, even at the same
    // pointer address. Override the destination with this surface generation so
    // DXVK recreates its presenter while keeping the game's device/resources.
    if((kind==2&&method==17)||(kind==13&&method==3)){
        *argumentCount=kind==2?5:6;auto window=dxvkAndroidGetWindowHandle();
        if(!window||deviceResetPending)return D3DERR_DEVICELOST;
        auto source=static_cast<const RECT*>(pointer(args[1])),destination=static_cast<const RECT*>(pointer(args[2]));
        auto dirty=static_cast<const RGNDATA*>(pointer(args[4]));
        return kind==2?static_cast<IDirect3DDevice9*>(object)->Present(source,destination,window,dirty):
            static_cast<IDirect3DSwapChain9*>(object)->Present(source,destination,window,dirty,args[5]);
    }
    // Log the first calls of each method; tokens span 0x7e000000..0x7e00ffff.
    static uint8_t methodCalls[4096];auto& calls=methodCalls[((token-methodBase)/16)&4095];
    if(calls<3&&++calls)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","D3D9 COM kind=%u method=%u",kind,method);
    // Counts belong to the guest COM wrapper. DXVK texture subresources
    // delegate AddRef/Release to their parent texture, so native counts can
    // include ownership through a different guest object. Returning them made
    // the game's release-until-zero loop call an already freed surface wrapper.
    if(method==1){*argumentCount=1;object->AddRef();return ++entry->references;}
    if(method==2){*argumentCount=1;
        // The game's detail rebuild releases the cube parent after every face
        // lookup, although only its first Release owns a parent reference.
        // Keep the callable wrapper until the acquired faces are released.
        if(!entry->references){
            if(entry->children)return 0;
            throw std::runtime_error("D3D9 COM Release without owned reference");
        }
        auto nativeReferences=object->Release();uint32_t references=--entry->references;
        if(kind==5)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","Surface Release object=%08x guestRefs=%u nativeRefs=%u",args[0],references,uint32_t(nativeReferences));
        if(!references){
            if(entry->children)return uint32_t(nativeReferences);
            auto parent=entry->parent;retireGuestObject(args[0]);
            if(parent){auto owner=objects.find(parent);if(owner!=objects.end()&&!--owner->second.children&&!owner->second.references)retireGuestObject(parent);}
        }
        return references;}
    if(method==0){
        *argumentCount=3;IUnknown* result=nullptr;HRESULT status=object->QueryInterface(*static_cast<const GUID*>(pointer(args[1])),reinterpret_cast<void**>(&result));
        if(SUCCEEDED(status))write(args[2],wrap(result,entry->kind));else write(args[2],0);return status;
    }
    if(kind==1){
        auto d3d=static_cast<IDirect3D9*>(object);
        switch(method){
        case 3:*argumentCount=2;return D3DERR_NOTAVAILABLE;
        case 4:*argumentCount=1;return d3d->GetAdapterCount();
        case 5:*argumentCount=4;return d3d->GetAdapterIdentifier(args[1],args[2],static_cast<D3DADAPTER_IDENTIFIER9*>(pointer(args[3])));
        case 6:*argumentCount=3;return d3d->GetAdapterModeCount(args[1],static_cast<D3DFORMAT>(args[2]));
        case 7:*argumentCount=5;return d3d->EnumAdapterModes(args[1],static_cast<D3DFORMAT>(args[2]),args[3],static_cast<D3DDISPLAYMODE*>(pointer(args[4])));
        case 8:*argumentCount=3;return d3d->GetAdapterDisplayMode(args[1],static_cast<D3DDISPLAYMODE*>(pointer(args[2])));
        case 9:*argumentCount=6;return d3d->CheckDeviceType(args[1],static_cast<D3DDEVTYPE>(args[2]),static_cast<D3DFORMAT>(args[3]),static_cast<D3DFORMAT>(args[4]),args[5]);
        case 10:{*argumentCount=7;auto format=static_cast<D3DFORMAT>(args[6]);auto type=static_cast<D3DRESOURCETYPE>(args[5]);
            HRESULT status=d3d->CheckDeviceFormat(args[1],static_cast<D3DDEVTYPE>(args[2]),static_cast<D3DFORMAT>(args[3]),args[4],type,format);
            if(FAILED(status)&&compressedFormat(format)&&!(args[4]&(D3DUSAGE_RENDERTARGET|D3DUSAGE_DEPTHSTENCIL))&&(type==D3DRTYPE_TEXTURE||type==D3DRTYPE_CUBETEXTURE||type==D3DRTYPE_SURFACE))
                status=d3d->CheckDeviceFormat(args[1],static_cast<D3DDEVTYPE>(args[2]),static_cast<D3DFORMAT>(args[3]),args[4],type,D3DFMT_A8B8G8R8);
            return status;}
        case 11:*argumentCount=7;return d3d->CheckDeviceMultiSampleType(args[1],static_cast<D3DDEVTYPE>(args[2]),static_cast<D3DFORMAT>(args[3]),args[4],static_cast<D3DMULTISAMPLE_TYPE>(args[5]),static_cast<DWORD*>(pointer(args[6])));
        case 12:*argumentCount=6;return d3d->CheckDepthStencilMatch(args[1],static_cast<D3DDEVTYPE>(args[2]),static_cast<D3DFORMAT>(args[3]),static_cast<D3DFORMAT>(args[4]),static_cast<D3DFORMAT>(args[5]));
        case 13:*argumentCount=5;return d3d->CheckDeviceFormatConversion(args[1],static_cast<D3DDEVTYPE>(args[2]),static_cast<D3DFORMAT>(args[3]),static_cast<D3DFORMAT>(args[4]));
        case 14:*argumentCount=4;return d3d->GetDeviceCaps(args[1],static_cast<D3DDEVTYPE>(args[2]),static_cast<D3DCAPS9*>(pointer(args[3])));
        case 15:*argumentCount=2;return d3d->GetAdapterMonitor(args[1])?0xf0000300:0;
        case 16:{
            *argumentCount=7;auto p=static_cast<const uint32_t*>(pointer(args[5]));if(!p||!args[6])return D3DERR_INVALIDCALL;
            if(!hostWindow.load())throw std::runtime_error("D3D9 CreateDevice requires Android surface");
            surfaceRequested=true;auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
            while(!surfaceAvailable){if(std::chrono::steady_clock::now()>deadline)throw std::runtime_error("Android surface handover timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            auto window=dxvkAndroidGetWindowHandle();if(!window)return D3DERR_DEVICELOST;
            D3DPRESENT_PARAMETERS parameters{};parameters.BackBufferWidth=p[0];parameters.BackBufferHeight=p[1];parameters.BackBufferFormat=static_cast<D3DFORMAT>(p[2]);parameters.BackBufferCount=hostBackBufferCount(p[3]);
            parameters.MultiSampleType=static_cast<D3DMULTISAMPLE_TYPE>(p[4]);parameters.MultiSampleQuality=p[5];parameters.SwapEffect=static_cast<D3DSWAPEFFECT>(p[6]);parameters.hDeviceWindow=window;
            parameters.Windowed=p[8];parameters.EnableAutoDepthStencil=p[9];parameters.AutoDepthStencilFormat=static_cast<D3DFORMAT>(p[10]);parameters.Flags=p[11];parameters.FullScreen_RefreshRateInHz=p[12];parameters.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
            // Guest D3D9 calls are serialized by the guest machine lock, so DXVK's
            // per-call device mutex only costs time on ~60k calls per race frame.
            IDirect3DDevice9* device=nullptr;HRESULT status=d3d->CreateDevice(args[1],static_cast<D3DDEVTYPE>(args[2]),window,args[4]&~DWORD(D3DCREATE_MULTITHREADED),&parameters,&device);
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","D3D9 backbuffer %ux%u CreateDevice result=%08x",parameters.BackBufferWidth,parameters.BackBufferHeight,uint32_t(status));
            // Without a device the game carries on and faults later in its own
            // code (PowerVR GE8322 reports): after its retry also fails, stop
            // here with the reason instead.
            static unsigned failures=0;failures=FAILED(status)?failures+1:0;
            if(FAILED(status)&&failures<2)return status;
            if(FAILED(status))throw std::runtime_error("La GPU no pudo crear el dispositivo grafico (Vulkan, CreateDevice "+
                std::to_string(uint32_t(status))+"). Usa \"Probar driver\" en el launcher para ver que le falta.");
            write(args[6],wrap(device,Kind::Device));return status;
        }
        }
    }
    if(kind==2){auto device=static_cast<IDirect3DDevice9*>(object);switch(method){
        case 9:{*argumentCount=2;D3DDEVICE_CREATION_PARAMETERS p{};HRESULT status=device->GetCreationParameters(&p);if(SUCCEEDED(status)){write(args[1],p.AdapterOrdinal);write(args[1]+4,p.DeviceType);write(args[1]+8,0xf0000301);write(args[1]+12,p.BehaviorFlags);}return status;}
        case 13:{*argumentCount=3;auto p=presentation(args[1]);IDirect3DSwapChain9* result=nullptr;HRESULT status=device->CreateAdditionalSwapChain(&p,&result);write(args[2],SUCCEEDED(status)?wrap(result,Kind::SwapChain):0);return status;}
        case 16:{*argumentCount=2;auto p=presentation(args[1]);HRESULT status=D3DERR_DEVICELOST;
            // DXVK throws (DxvkError) when it cannot rebuild the swap chain; Windows
            // would report a lost device, which the game retries (Mali G615 report).
            // The old Android window can stay busy for a moment: retry once before giving up.
            for(int attempt=0;attempt<2;++attempt){
                try{status=device->Reset(&p);break;}catch(...){
                    NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"NFSU2","D3D9 Reset raised a DXVK error (attempt %d)",attempt+1);status=D3DERR_DEVICELOST;
                    if(!attempt)std::this_thread::sleep_for(std::chrono::milliseconds(100));}
            }
            deviceResetPending=status==D3DERR_DEVICELOST;
            stateCache.invalidateAll(device,args[0]);
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","D3D9 Reset backbuffer %ux%u result=%08x",p.BackBufferWidth,p.BackBufferHeight,uint32_t(status));return status;}
        case 23:{*argumentCount=9;if(args[8])throw std::runtime_error("Shared texture handle pending");if(!args[7])return D3DERR_INVALIDCALL;
            auto original=static_cast<D3DFORMAT>(args[5]),format=nativeTextureFormat(device,original,args[4],D3DRTYPE_TEXTURE);IDirect3DTexture9* texture=nullptr;
            HRESULT status=device->CreateTexture(args[1],args[2],args[3],args[4],format,static_cast<D3DPOOL>(args[6]),&texture,nullptr);
            uint32_t address=SUCCEEDED(status)?wrap(texture,Kind::Texture):0;
            if(address&&format!=original){objects.at(address).compressed.texture=std::make_shared<CompressedTexture>(original,args[1],args[2],texture->GetLevelCount(),1);static unsigned fallbacks=0;if(++fallbacks<=8||!(fallbacks&255))NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","CPU DXT fallback texture %ux%u format=%u (%u so far)",args[1],args[2],original,fallbacks);}
            write(args[7],address);return status;}
        case 25:{*argumentCount=8;if(args[7])throw std::runtime_error("Shared cube handle pending");if(!args[6])return D3DERR_INVALIDCALL;
            auto original=static_cast<D3DFORMAT>(args[4]),format=nativeTextureFormat(device,original,args[3],D3DRTYPE_CUBETEXTURE);IDirect3DCubeTexture9* texture=nullptr;
            HRESULT status=device->CreateCubeTexture(args[1],args[2],args[3],format,static_cast<D3DPOOL>(args[5]),&texture,nullptr);
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"NFSU2","D3D9 CreateCubeTexture edge=%u levels=%u usage=%08x format=%u nativeFormat=%u pool=%u status=%08x output=%08x",args[1],args[2],args[3],unsigned(original),unsigned(format),args[5],uint32_t(status),args[6]);
            uint32_t address=SUCCEEDED(status)?wrap(texture,Kind::Cube):0;
            if(address&&format!=original)objects.at(address).compressed.texture=std::make_shared<CompressedTexture>(original,args[1],args[1],texture->GetLevelCount(),6);
            write(args[6],address);return status;}
#include "d3d9_device_methods.inc"
    }}
    if(kind==3){auto texture=static_cast<IDirect3DTexture9*>(object);
        if(method==17){*argumentCount=3;auto desc=static_cast<D3DSURFACE_DESC*>(pointer(args[2]));HRESULT status=texture->GetLevelDesc(args[1],desc);if(SUCCEEDED(status))describeOriginal(args[0],desc);return status;}
        if(method==18){*argumentCount=3;IDirect3DSurface9* surface=nullptr;HRESULT status=texture->GetSurfaceLevel(args[1],&surface);uint32_t address=SUCCEEDED(status)?wrap(surface,Kind::Surface):0;if(address){attachTextureSurface(args[0],address);auto view=compressionView(args[0]);view.level=args[1];objects.at(address).compressed=view;}write(args[2],address);return status;}
        if(method==19){*argumentCount=5;return lockTexture(args[0],args[1],args[2],static_cast<const RECT*>(pointer(args[3])),args[4]);}
        if(method==20){*argumentCount=2;copyLockBack(args[0],args[1]);HRESULT status=texture->UnlockRect(args[1]);releaseLock(args[0],args[1]);return status;}}
    if(kind==4){auto texture=static_cast<IDirect3DCubeTexture9*>(object);
        if(method==17){*argumentCount=3;auto desc=static_cast<D3DSURFACE_DESC*>(pointer(args[2]));HRESULT status=texture->GetLevelDesc(args[1],desc);if(SUCCEEDED(status))describeOriginal(args[0],desc);return status;}
        if(method==18){*argumentCount=4;IDirect3DSurface9* surface=nullptr;HRESULT status=texture->GetCubeMapSurface(static_cast<D3DCUBEMAP_FACES>(args[1]),args[2],&surface);uint32_t address=SUCCEEDED(status)?wrap(surface,Kind::Surface):0;if(address){attachTextureSurface(args[0],address);auto view=compressionView(args[0]);view.face=args[1];view.level=args[2];objects.at(address).compressed=view;}write(args[3],address);return status;}
        if(method==19){*argumentCount=6;return lockCube(args[0],args[1],args[2],args[3],static_cast<const RECT*>(pointer(args[4])),args[5]);}
        if(method==20){*argumentCount=3;uint32_t subresource=args[1]*32+args[2];copyLockBack(args[0],subresource);HRESULT status=texture->UnlockRect(static_cast<D3DCUBEMAP_FACES>(args[1]),args[2]);releaseLock(args[0],subresource);return status;}}
    if(kind==5){auto surface=static_cast<IDirect3DSurface9*>(object);
        if(method==12){*argumentCount=2;auto desc=static_cast<D3DSURFACE_DESC*>(pointer(args[1]));HRESULT status=surface->GetDesc(desc);if(SUCCEEDED(status))describeOriginal(args[0],desc);return status;}
        if(method==13){*argumentCount=4;return lockSurface(args[0],args[1],static_cast<const RECT*>(pointer(args[2])),args[3]);}
        if(method==14){*argumentCount=1;copyLockBack(args[0],0);HRESULT status=surface->UnlockRect();releaseLock(args[0],0);return status;}}
    if(kind==6||kind==7){
        if(method==11){*argumentCount=5;return kind==6?lockBuffer<IDirect3DVertexBuffer9,D3DVERTEXBUFFER_DESC>(args[0],args[1],args[2],args[3],args[4]):lockBuffer<IDirect3DIndexBuffer9,D3DINDEXBUFFER_DESC>(args[0],args[1],args[2],args[3],args[4]);}
        if(method==12){*argumentCount=1;copyLockBack(args[0],0);HRESULT status=kind==6?static_cast<IDirect3DVertexBuffer9*>(object)->Unlock():static_cast<IDirect3DIndexBuffer9*>(object)->Unlock();releaseLock(args[0],0);return status;}}
    if(kind==11&&method==5){*argumentCount=1;HRESULT status=static_cast<IDirect3DStateBlock9*>(object)->Apply();stateCache.invalidateAll(stateCache.device,stateCache.deviceGuest);return status;}
#include "d3d9_resource_methods.inc"
    throw std::runtime_error("D3D9 guest method pending: kind="+std::to_string(kind)+" slot="+std::to_string(method));
}

uint32_t dispatchGuestD3D9(uint32_t token,const uint32_t* args,uint32_t* argumentCount){
    uint64_t fast=tryDispatchGuestD3D9Fast(token,args);
    if(__builtin_expect(static_cast<int64_t>(fast)<0,1)){
        *argumentCount=(static_cast<uint32_t>(fast>>32)&0x7fffffffu)/4u;
        return static_cast<uint32_t>(fast);
    }
    return dispatchGuestD3D9Slow(token,args,argumentCount);
}
