#include "../../android/app/src/main/cpp/guest_memory.h"
#include "../../android/app/src/main/cpp/guest_heap.h"
#include "../../android/app/src/main/cpp/android_resolution.h"
#include "../../android/app/src/main/cpp/d3d9_bridge.cpp"

extern "C" IDirect3D9* Direct3DCreate9(UINT){return nullptr;}
extern "C" void dxvkAndroidSetWindow(ANativeWindow*){}
extern "C" HWND dxvkAndroidGetWindowHandle(){return nullptr;}
extern "C" void dxvkAndroidSetRenderSize(uint32_t,uint32_t){}
#ifndef __ANDROID__
extern "C" ANativeWindow* dxvkCreateTestWindow(){return nullptr;}
extern "C" void dxvkDestroyTestWindow(ANativeWindow*){}
#endif
namespace {
GuestMemory testMemory;
GuestHeaps testHeaps(testMemory);
uint32_t testAllocate(uint32_t size){return testHeaps.alloc(GuestHeaps::process,8,size);}
void testFree(uint32_t address){if(!testHeaps.free(GuestHeaps::process,address))throw std::runtime_error("COM wrapper double free");}
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
struct ParentCountedSurface: IUnknown {
    ULONG refs=2; // One parent reference and one acquired surface reference.
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** output) override {*output=nullptr;return E_NOINTERFACE;}
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {require(refs>0,"Native reference underflow");return --refs;}
};
struct DelegatedSurface: IUnknown {
    ParentCountedSurface& owner;
    explicit DelegatedSurface(ParentCountedSurface& value):owner(value){}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** output) override {*output=nullptr;return E_NOINTERFACE;}
    ULONG STDMETHODCALLTYPE AddRef() override {return owner.AddRef();}
    ULONG STDMETHODCALLTYPE Release() override {return owner.Release();}
};
uint32_t invoke(uint32_t surface,uint32_t method){uint32_t args[]={surface},count=0;
    uint32_t result=dispatchGuestD3D9(methodBase+5*4096+method*16,args,&count);
    require(count==1,"COM method stack cleanup differs");return result;
}
struct MockStateBlock: IDirect3DStateBlock9 {
    ULONG refs=1;
    unsigned applies=0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** out) override {*out=nullptr;return E_NOINTERFACE;}
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {require(refs>0,"StateBlock ref underflow");return --refs;}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Capture() override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE Apply() override {++applies;return D3D_OK;}
};
struct MockDevice: IDirect3DDevice9 {
    ULONG refs=1;
    MockStateBlock* block=nullptr;
    unsigned renderStateCalls=0,samplerCalls=0,tssCalls=0,textureCalls=0,streamCalls=0;
    unsigned indicesCalls=0,declCalls=0,vsCalls=0,psCalls=0,fvfCalls=0,drawUpCalls=0,drawIdxUpCalls=0;
    unsigned beginSbCalls=0,endSbCalls=0,dipCalls=0;
    DWORD lastRsState=0,lastRsVal=0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** out) override {*out=nullptr;return E_NOINTERFACE;}
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {require(refs>0,"Device ref underflow");return --refs;}
    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override {return D3D_OK;}
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override {return 0;}
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT,D3DDISPLAYMODE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT,UINT,IDirect3DSurface9*) override {return D3D_OK;}
    void STDMETHODCALLTYPE SetCursorPosition(int,int,DWORD) override {}
    WINBOOL STDMETHODCALLTYPE ShowCursor(WINBOOL) override {return FALSE;}
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS*,IDirect3DSwapChain9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT,IDirect3DSwapChain9**) override {return E_NOTIMPL;}
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override {return 1;}
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE Present(const RECT*,const RECT*,HWND,const RGNDATA*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT,UINT,D3DBACKBUFFER_TYPE,IDirect3DSurface9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT,D3DRASTER_STATUS*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(WINBOOL) override {return D3D_OK;}
    void STDMETHODCALLTYPE SetGammaRamp(UINT,DWORD,const D3DGAMMARAMP*) override {}
    void STDMETHODCALLTYPE GetGammaRamp(UINT,D3DGAMMARAMP*) override {}
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT,UINT,UINT,DWORD,D3DFORMAT,D3DPOOL,IDirect3DTexture9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT,UINT,UINT,UINT,DWORD,D3DFORMAT,D3DPOOL,IDirect3DVolumeTexture9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT,UINT,DWORD,D3DFORMAT,D3DPOOL,IDirect3DCubeTexture9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT,DWORD,DWORD,D3DPOOL,IDirect3DVertexBuffer9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT,DWORD,D3DFORMAT,D3DPOOL,IDirect3DIndexBuffer9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT,UINT,D3DFORMAT,D3DMULTISAMPLE_TYPE,DWORD,WINBOOL,IDirect3DSurface9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT,UINT,D3DFORMAT,D3DMULTISAMPLE_TYPE,DWORD,WINBOOL,IDirect3DSurface9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9*,const RECT*,IDirect3DSurface9*,const POINT*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9*,IDirect3DBaseTexture9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9*,IDirect3DSurface9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT,IDirect3DSurface9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9*,const RECT*,IDirect3DSurface9*,const RECT*,D3DTEXTUREFILTERTYPE) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9*,const RECT*,D3DCOLOR) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT,UINT,D3DFORMAT,D3DPOOL,IDirect3DSurface9**,HANDLE*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD,IDirect3DSurface9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD,IDirect3DSurface9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE BeginScene() override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE EndScene() override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE Clear(DWORD,const D3DRECT*,DWORD,D3DCOLOR,float,DWORD) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE,const D3DMATRIX*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE,D3DMATRIX*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE,const D3DMATRIX*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetLight(DWORD,const D3DLIGHT9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetLight(DWORD,D3DLIGHT9*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD,WINBOOL) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD,WINBOOL*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD,const float*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD,float*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE s,DWORD v) override {++renderStateCalls;lastRsState=s;lastRsVal=v;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE,DWORD*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE,IDirect3DStateBlock9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override {++beginSbCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** out) override {++endSbCalls;if(block&&out){block->AddRef();*out=block;}return D3D_OK;}
    HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD,IDirect3DBaseTexture9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD,IDirect3DBaseTexture9*) override {++textureCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD,D3DTEXTURESTAGESTATETYPE,DWORD*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD,D3DTEXTURESTAGESTATETYPE,DWORD) override {++tssCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD,D3DSAMPLERSTATETYPE,DWORD*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD,D3DSAMPLERSTATETYPE,DWORD) override {++samplerCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT,const PALETTEENTRY*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT,PALETTEENTRY*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(WINBOOL) override {return D3D_OK;}
    WINBOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override {return FALSE;}
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float) override {return D3D_OK;}
    float STDMETHODCALLTYPE GetNPatchMode() override {return 0.f;}
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE,UINT,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE,INT,UINT,UINT,UINT,UINT) override {++dipCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE,UINT,const void*,UINT) override {++drawUpCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE,UINT,UINT,UINT,const void*,D3DFORMAT,const void*,UINT) override {++drawIdxUpCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE ProcessVertices(UINT,UINT,UINT,IDirect3DVertexBuffer9*,IDirect3DVertexDeclaration9*,DWORD) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9*,IDirect3DVertexDeclaration9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9*) override {++declCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD) override {++fvfCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD*,IDirect3DVertexShader9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9*) override {++vsCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT,const float*,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT,float*,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT,const int*,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT,int*,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT,const WINBOOL*,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT,WINBOOL*,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT,IDirect3DVertexBuffer9*,UINT,UINT) override {++streamCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT,IDirect3DVertexBuffer9**,UINT*,UINT*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT,UINT*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9*) override {++indicesCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD*,IDirect3DPixelShader9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9*) override {++psCalls;return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT,const float*,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT,float*,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT,const int*,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT,int*,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT,const WINBOOL*,UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT,WINBOOL*,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT,const float*,const D3DRECTPATCH_INFO*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT,const float*,const D3DTRIPATCH_INFO*) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT) override {return D3D_OK;}
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE,IDirect3DQuery9**) override {return E_NOTIMPL;}
};
uint32_t invokeMethod(uint32_t kind,uint32_t method,std::initializer_list<uint32_t> argList,uint32_t expectedArgc){
    uint32_t args[16]{};uint32_t i=0;for(uint32_t v:argList)args[i++]=v;
    uint32_t count=0;
    uint32_t result=dispatchGuestD3D9(methodBase+kind*4096+method*16,args,&count);
    require(count==expectedArgc,"COM method stack cleanup differs");
    return result;
}
void testGuestCountedKinds(){
    for(Kind k:{Kind::Texture,Kind::Cube,Kind::VertexBuffer,Kind::IndexBuffer}){
        ParentCountedSurface native;native.refs=1;
        uint32_t handle=wrap(&native,k);
        uint32_t kindId=static_cast<uint32_t>(k);
        require(invokeMethod(kindId,1,{handle},1)==2&&native.refs==1,"Guest-counted AddRef touched native count");
        require(invokeMethod(kindId,1,{handle},1)==3&&native.refs==1,"Second guest-counted AddRef touched native count");
        // Re-wrapping while live simulates a Get* call adding a native ref that wrap() must balance.
        native.AddRef();
        require(wrap(&native,k)==handle&&native.refs==1,"Re-wrap leaked duplicate native ref");
        require(invokeMethod(kindId,2,{handle},1)==3&&native.refs==1,"Guest-counted Release touched native count early");
        require(invokeMethod(kindId,2,{handle},1)==2&&native.refs==1,"Guest-counted Release touched native count early");
        require(invokeMethod(kindId,2,{handle},1)==1&&native.refs==1,"Guest-counted Release touched native count early");
        require(invokeMethod(kindId,2,{handle},1)==0&&native.refs==0&&objects.empty()&&addresses.empty(),"Final guest-counted Release did not free native ref");
    }
    // shutdownD3D9Bridge must release exactly 1 native ref even when guest references > 1.
    ParentCountedSurface liveTex;liveTex.refs=1;
    uint32_t handle=wrap(&liveTex,Kind::Texture);
    require(invokeMethod(3,1,{handle},1)==2&&invokeMethod(3,1,{handle},1)==3&&liveTex.refs==1,"Setup for shutdown refcount test failed");
    shutdownD3D9Bridge();
    require(liveTex.refs==0&&objects.empty()&&addresses.empty(),"shutdownD3D9Bridge over-released guest-counted texture");
}
void testDeviceStateCache(){
    MockStateBlock block;
    MockDevice dev;dev.block=&block;
    ParentCountedSurface tex,vb,ib,decl,vs,ps;
    tex.refs=vb.refs=ib.refs=decl.refs=vs.refs=ps.refs=1;
    uint32_t devH=wrap(&dev,Kind::Device);
    uint32_t texH=wrap(&tex,Kind::Texture),vbH=wrap(&vb,Kind::VertexBuffer),ibH=wrap(&ib,Kind::IndexBuffer);
    uint32_t declH=wrap(&decl,Kind::Declaration),vsH=wrap(&vs,Kind::VertexShader),psH=wrap(&ps,Kind::PixelShader);
    // Redundant calls hit cache; changed calls forward.
    require(invokeMethod(2,57,{devH,D3DRS_ZENABLE,1},3)==D3D_OK&&dev.renderStateCalls==1,"RS first");
    require(invokeMethod(2,57,{devH,D3DRS_ZENABLE,1},3)==D3D_OK&&dev.renderStateCalls==1,"RS cached");
    require(invokeMethod(2,57,{devH,D3DRS_ZENABLE,0},3)==D3D_OK&&dev.renderStateCalls==2,"RS changed");
    require(invokeMethod(2,69,{devH,0,D3DSAMP_MAGFILTER,2},4)==D3D_OK&&dev.samplerCalls==1,"Sampler first");
    require(invokeMethod(2,69,{devH,0,D3DSAMP_MAGFILTER,2},4)==D3D_OK&&dev.samplerCalls==1,"Sampler cached");
    require(invokeMethod(2,69,{devH,0,D3DSAMP_MAGFILTER,3},4)==D3D_OK&&dev.samplerCalls==2,"Sampler changed");
    require(invokeMethod(2,67,{devH,0,D3DTSS_COLOROP,4},4)==D3D_OK&&dev.tssCalls==1,"TSS first");
    require(invokeMethod(2,67,{devH,0,D3DTSS_COLOROP,4},4)==D3D_OK&&dev.tssCalls==1,"TSS cached");
    require(invokeMethod(2,67,{devH,0,D3DTSS_COLOROP,2},4)==D3D_OK&&dev.tssCalls==2,"TSS changed");
    require(invokeMethod(2,65,{devH,0,texH},3)==D3D_OK&&dev.textureCalls==1,"Tex first");
    require(invokeMethod(2,65,{devH,0,texH},3)==D3D_OK&&dev.textureCalls==1,"Tex cached");
    require(invokeMethod(2,65,{devH,0,0},3)==D3D_OK&&dev.textureCalls==2,"Tex clear");
    require(invokeMethod(2,100,{devH,0,vbH,16,32},5)==D3D_OK&&dev.streamCalls==1,"VB first");
    require(invokeMethod(2,100,{devH,0,vbH,16,32},5)==D3D_OK&&dev.streamCalls==1,"VB cached");
    require(invokeMethod(2,100,{devH,0,vbH,32,32},5)==D3D_OK&&dev.streamCalls==2,"VB offset changed");
    require(invokeMethod(2,100,{devH,0,0,0,0},5)==D3D_OK&&dev.streamCalls==3,"VB null");
    require(invokeMethod(2,100,{devH,0,0,12,64},5)==D3D_OK&&dev.streamCalls==3,"VB null ignores offset/stride");
    require(invokeMethod(2,104,{devH,ibH},2)==D3D_OK&&dev.indicesCalls==1,"IB first");
    require(invokeMethod(2,104,{devH,ibH},2)==D3D_OK&&dev.indicesCalls==1,"IB cached");
    require(invokeMethod(2,87,{devH,declH},2)==D3D_OK&&dev.declCalls==1,"Decl first");
    require(invokeMethod(2,87,{devH,declH},2)==D3D_OK&&dev.declCalls==1,"Decl cached");
    require(invokeMethod(2,92,{devH,vsH},2)==D3D_OK&&dev.vsCalls==1,"VS first");
    require(invokeMethod(2,92,{devH,vsH},2)==D3D_OK&&dev.vsCalls==1,"VS cached");
    require(invokeMethod(2,107,{devH,psH},2)==D3D_OK&&dev.psCalls==1,"PS first");
    require(invokeMethod(2,107,{devH,psH},2)==D3D_OK&&dev.psCalls==1,"PS cached");
    // DrawIndexedPrimitive fast path.
    require(invokeMethod(2,82,{devH,D3DPT_TRIANGLELIST,0,0,4,0,2},7)==D3D_OK&&dev.dipCalls==1,"DIP forwarded");
    // SetFVF invalidates vertex declaration; DrawPrimitiveUP invalidates stream 0; DrawIndexedPrimitiveUP invalidates stream 0 and indices.
    require(invokeMethod(2,89,{devH,0x102},2)==D3D_OK&&dev.fvfCalls==1,"SetFVF");
    require(invokeMethod(2,87,{devH,declH},2)==D3D_OK&&dev.declCalls==2,"Decl invalidated by SetFVF");
    require(invokeMethod(2,100,{devH,0,vbH,0,16},5)==D3D_OK&&dev.streamCalls==4,"VB rebind");
    require(invokeMethod(2,83,{devH,D3DPT_TRIANGLELIST,1,0,16},5)==D3D_OK&&dev.drawUpCalls==1,"DrawPrimitiveUP");
    require(invokeMethod(2,100,{devH,0,vbH,0,16},5)==D3D_OK&&dev.streamCalls==5,"VB invalidated by DrawPrimitiveUP");
    require(invokeMethod(2,84,{devH,D3DPT_TRIANGLELIST,0,3,1,0,D3DFMT_INDEX16,0,16},9)==D3D_OK&&dev.drawIdxUpCalls==1,"DrawIndexedPrimitiveUP");
    require(invokeMethod(2,100,{devH,0,vbH,0,16},5)==D3D_OK&&dev.streamCalls==6,"VB invalidated by DrawIndexedPrimitiveUP");
    require(invokeMethod(2,104,{devH,ibH},2)==D3D_OK&&dev.indicesCalls==2,"IB invalidated by DrawIndexedPrimitiveUP");
    // BeginStateBlock bypasses cache; EndStateBlock resumes caching; StateBlock::Apply invalidates cache.
    uint32_t outSb=allocateGuest(4);
    require(invokeMethod(2,60,{devH},1)==D3D_OK&&dev.beginSbCalls==1,"BeginStateBlock");
    require(invokeMethod(2,57,{devH,D3DRS_ZENABLE,0},3)==D3D_OK&&dev.renderStateCalls==3,"RS bypassed while recording");
    require(invokeMethod(2,61,{devH,outSb},2)==D3D_OK&&dev.endSbCalls==1,"EndStateBlock");
    uint32_t sbH=0;std::memcpy(&sbH,pointer(outSb),4);freeGuest(outSb);require(sbH!=0,"StateBlock handle");
    require(invokeMethod(2,57,{devH,D3DRS_ZENABLE,0},3)==D3D_OK&&dev.renderStateCalls==3,"RS cached again after EndStateBlock");
    require(invokeMethod(11,5,{sbH},1)==D3D_OK&&block.applies==1,"StateBlock::Apply");
    require(invokeMethod(2,57,{devH,D3DRS_ZENABLE,0},3)==D3D_OK&&dev.renderStateCalls==4,"RS invalidated by StateBlock::Apply");
    // Retiring a resource clears its cached slots so handle reuse cannot alias.
    require(invokeMethod(2,65,{devH,0,texH},3)==D3D_OK&&dev.textureCalls==3,"Tex bind before retire");
    require(invokeMethod(3,2,{texH},1)==0,"Tex retired");
    tex.refs=1;uint32_t texH2=wrap(&tex,Kind::Texture);
    require(invokeMethod(2,65,{devH,0,texH2},3)==D3D_OK&&dev.textureCalls==4,"Tex re-bound after retire");
    require(invokeMethod(2,100,{devH,0,vbH,0,16},5)==D3D_OK&&dev.streamCalls==7,"VB re-bound after StateBlock::Apply");
    require(invokeMethod(6,2,{vbH},1)==0,"VB retired");
    vb.refs=1;uint32_t vbH2=wrap(&vb,Kind::VertexBuffer);
    require(invokeMethod(2,100,{devH,0,vbH2,0,16},5)==D3D_OK&&dev.streamCalls==8,"VB re-bound after retire");
    require(invokeMethod(2,104,{devH,ibH},2)==D3D_OK&&dev.indicesCalls==3,"IB re-bound after StateBlock::Apply");
    require(invokeMethod(7,2,{ibH},1)==0,"IB retired");
    ib.refs=1;uint32_t ibH2=wrap(&ib,Kind::IndexBuffer);
    require(invokeMethod(2,104,{devH,ibH2},2)==D3D_OK&&dev.indicesCalls==4,"IB re-bound after retire");
    require(invokeMethod(2,87,{devH,declH},2)==D3D_OK&&dev.declCalls==3,"Decl re-bound after StateBlock::Apply");
    require(invokeMethod(10,2,{declH},1)==0,"Decl retired");
    decl.refs=1;uint32_t declH2=wrap(&decl,Kind::Declaration);
    require(invokeMethod(2,87,{devH,declH2},2)==D3D_OK&&dev.declCalls==4,"Decl re-bound after retire");
    require(invokeMethod(2,92,{devH,vsH},2)==D3D_OK&&dev.vsCalls==2,"VS re-bound after StateBlock::Apply");
    require(invokeMethod(8,2,{vsH},1)==0,"VS retired");
    vs.refs=1;uint32_t vsH2=wrap(&vs,Kind::VertexShader);
    require(invokeMethod(2,92,{devH,vsH2},2)==D3D_OK&&dev.vsCalls==3,"VS re-bound after retire");
    require(invokeMethod(2,107,{devH,psH},2)==D3D_OK&&dev.psCalls==2,"PS re-bound after StateBlock::Apply");
    require(invokeMethod(9,2,{psH},1)==0,"PS retired");
    ps.refs=1;uint32_t psH2=wrap(&ps,Kind::PixelShader);
    require(invokeMethod(2,107,{devH,psH2},2)==D3D_OK&&dev.psCalls==3,"PS re-bound after retire");
    shutdownD3D9Bridge();
    require(objects.empty()&&addresses.empty()&&stateCache.device==nullptr,"Bridge cleanup after state cache test");
}
void testFastDispatchAndManyTextures(){
    MockDevice dev;
    uint32_t devH=wrap(&dev,Kind::Device);
    auto checkFast=[&](uint32_t kind,uint32_t method,std::initializer_list<uint32_t> argList,uint32_t expectedArgc,const char* label){
        uint32_t args[16]{};uint32_t i=0;for(uint32_t v:argList)args[i++]=v;
        uint64_t packed=tryDispatchGuestD3D9Fast(methodBase+kind*4096+method*16,args);
        require(static_cast<int64_t>(packed)<0,label);
        require(static_cast<uint32_t>(packed)==D3D_OK||kind!=2,label);
        require((static_cast<uint32_t>(packed>>32)&0x7fffffffu)==expectedArgc*4u,label);
        return static_cast<uint32_t>(packed);
    };
    // Cache miss + hit on SetRenderState.
    checkFast(2,57,{devH,D3DRS_ZENABLE,1},3,"Fast RS miss");
    require(dev.renderStateCalls==1,"Fast RS miss did not forward");
    checkFast(2,57,{devH,D3DRS_ZENABLE,1},3,"Fast RS hit");
    require(dev.renderStateCalls==1,"Fast RS hit forwarded");
    // Hot non-cached draw, constant, transform, and viewport methods stay on fast path.
    checkFast(2,81,{devH,D3DPT_TRIANGLELIST,0,2},4,"Fast DrawPrimitive");
    checkFast(2,82,{devH,D3DPT_TRIANGLELIST,0,0,4,0,2},7,"Fast DrawIndexedPrimitive");
    require(dev.dipCalls==1,"Fast DIP did not forward");
    uint32_t dataVa=allocateGuest(64);
    checkFast(2,94,{devH,0,dataVa,4},4,"Fast SetVertexShaderConstantF");
    checkFast(2,109,{devH,0,dataVa,1},4,"Fast SetPixelShaderConstantF");
    checkFast(2,44,{devH,D3DTS_VIEW,dataVa},3,"Fast SetTransform");
    checkFast(2,47,{devH,dataVa},2,"Fast SetViewport");
    freeGuest(dataVa);
    // 3,000 live wrapped textures: AddRef, SetTexture, Release stay fast (>99% fast hits).
    constexpr size_t kTextures=3000;
    std::vector<ParentCountedSurface> natives(kTextures);
    std::vector<uint32_t> handles(kTextures);
    for(size_t i=0;i<kTextures;++i){natives[i].refs=1;handles[i]=wrap(&natives[i],Kind::Texture);}
    uint64_t fastHits=0,total=0;
    for(size_t i=0;i<kTextures;++i){
        uint32_t a1[]={handles[i]};
        uint32_t a2[]={devH,0,handles[i]};
        uint64_t r1=tryDispatchGuestD3D9Fast(methodBase+3*4096+1*16,a1);
        uint64_t r2=tryDispatchGuestD3D9Fast(methodBase+2*4096+65*16,a2);
        uint64_t r3=tryDispatchGuestD3D9Fast(methodBase+3*4096+2*16,a1);
        fastHits+=(static_cast<int64_t>(r1)<0)+(static_cast<int64_t>(r2)<0)+(static_cast<int64_t>(r3)<0);
        total+=3;
        require(natives[i].refs==1,"Guest-counted texture mutated native refcount");
    }
    require(fastHits*100>total*99,"Expected >99% fast hits across 3000 textures");
    require(dev.textureCalls==kTextures,"SetTexture miss forwarding mismatch");
    shutdownD3D9Bridge();
    require(objects.empty()&&addresses.empty()&&stateCache.device==nullptr,"Bridge cleanup after 3000-texture test");
}
}
int main(){try {
    configureD3D9Bridge(testMemory.base(),testAllocate,testFree);
    ParentCountedSurface native;
    auto surface=wrap(&native,Kind::Surface);
    require(invoke(surface,2)==0,"Final guest Release exposed parent's native count");
    require(native.refs==1&&objects.empty()&&addresses.empty(),"Guest wrapper or parent lifetime differs");
    native.AddRef();surface=wrap(&native,Kind::Surface);
    native.AddRef();require(wrap(&native,Kind::Surface)==surface,"Repeated acquisition lost COM identity");
    require(invoke(surface,1)==3&&native.refs==4,"Guest AddRef exposed parent's native count");
    require(invoke(surface,2)==2&&invoke(surface,2)==1&&invoke(surface,2)==0,"Guest Release sequence differs");
    require(native.refs==1&&objects.empty()&&addresses.empty(),"Surface consumed parent reference or leaked wrapper");
    native.AddRef();surface=wrap(&native,Kind::Surface);
    retainInitialDepthDescriptor(0x870854,surface);
    require(native.refs==3&&invoke(surface,2)==1&&invoke(surface,2)==0,
        "Engine's aliased depth descriptor did not survive its first Release");
    require(native.refs==1&&objects.empty()&&addresses.empty(),"Depth descriptor references leaked");
    ParentCountedSurface cube;cube.refs=1;
    auto cubeHandle=wrap(&cube,Kind::Cube);
    cube.AddRef();DelegatedSurface face(cube);
    auto faceHandle=wrap(&face,Kind::Surface);attachTextureSurface(cubeHandle,faceHandle);
    {uint32_t arguments[]={cubeHandle},count=0;
        auto result=dispatchGuestD3D9(methodBase+4*4096+2*16,arguments,&count);
        require(result==1&&cube.refs==1&&objects.count(cubeHandle),"Parent wrapper vanished while a cube face remains");
        result=dispatchGuestD3D9(methodBase+4*4096+2*16,arguments,&count);
        require(result==0&&cube.refs==1,"Repeated detail rebuild Release consumed an owned cube face");
    }
    require(invoke(faceHandle,2)==0&&cube.refs==0&&objects.empty()&&addresses.empty(),
        "Cube wrapper or delegated face remained after final release");
    testGuestCountedKinds();
    testDeviceStateCache();
    testFastDispatchAndManyTextures();
    auto modes=androidRenderModes(2340,1080,1170,540);
    require(modes[0].width==584&&modes[0].height==270&&modes[1].width==1170&&modes[1].height==540,"Scaled Android modes differ");
    require(modes[2].width==1754&&modes[2].height==810&&modes[3].width==2340&&modes[3].height==1080,"Native Android modes differ");
    require(modes[4].width==1280&&modes[4].height==720&&modes[5].width==1170&&modes[5].height==540,"Fallback/launch Android modes differ");
    std::puts("COM lifetime, state cache, packed fast path (3000 textures) and Android modes passed");return 0;
}catch(const std::exception& error){std::fprintf(stderr,"%s\n",error.what());return 1;}}
