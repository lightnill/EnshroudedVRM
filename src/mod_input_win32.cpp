#include "mod_input_win32.hpp"
#include "mod_settings_service.hpp"
#include "runtime_log.hpp"
#ifdef EVRM_DEV_HELPER
#include "dev_virtual_menu.hpp"
#endif
#if defined(EVRM_DEV_HELPER) && !defined(EVRM_MOD_INPUT_TESTING)
#include "dev_helper_input.hpp"
#endif
#include <atomic>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>
#include <algorithm>
#include <stdexcept>
#include <chrono>
#include <cstdio>
namespace evrm {
namespace {
constexpr wchar_t property_name[]=L"EnshroudedVRM.ModInput.1";
using Raw=decltype(&GetRawInputData);using Clip=decltype(&ClipCursor);using Warp=decltype(&SetCursorPos);
using Cursor=decltype(&SetCursor);using Def=decltype(&DefWindowProcW);
using Capture=decltype(&SetCapture);using Release=decltype(&ReleaseCapture);
struct Functions {Raw raw=nullptr;Clip clip=nullptr;Warp warp=nullptr;Cursor cursor=nullptr;Def def=nullptr;Capture capture=nullptr;Release release=nullptr;};
Functions originals;
std::bitset<7> chained_input{};
#ifdef EVRM_DEV_HELPER
using Foreground=decltype(&SetForegroundWindow);using Active=decltype(&SetActiveWindow);using Raise=decltype(&BringWindowToTop);
Foreground original_foreground=nullptr;Active original_active=nullptr;Raise original_raise=nullptr;
using Position=decltype(&SetWindowPos);using Show=decltype(&ShowWindow);
Position original_position=nullptr;Show original_show=nullptr;
using ForegroundQuery=decltype(&GetForegroundWindow);
ForegroundQuery original_foreground_query=nullptr;
using CursorPosition=decltype(&GetCursorPos);
CursorPosition original_cursor_position=nullptr;
#endif
template<class Function>Function procedure_address(HMODULE module,const char* name)noexcept {
    const auto address=GetProcAddress(module,name);Function result=nullptr;
    static_assert(sizeof result==sizeof address);std::memcpy(&result,&address,sizeof result);return result;
}
thread_local const RAWINPUT* owned_packet=nullptr;
struct PacketScope {const RAWINPUT* before;explicit PacketScope(const RAWINPUT& p):before(owned_packet){owned_packet=&p;}~PacketScope(){owned_packet=before;}};
constexpr unsigned raw_key_count=1280;
unsigned virtual_key(unsigned key)noexcept {
    if(key==VK_LSHIFT||key==VK_RSHIFT)return VK_SHIFT;
    if(key==VK_LCONTROL||key==VK_RCONTROL)return VK_CONTROL;
    if(key==VK_LMENU||key==VK_RMENU)return VK_MENU;
    return key;
}
unsigned raw_identity(const RAWKEYBOARD& key)noexcept {
    if(key.VKey>=256||key.MakeCode>255)return raw_key_count;
    return key.MakeCode?(unsigned(key.MakeCode)|((key.Flags&(RI_KEY_E0|RI_KEY_E1))<<7)):(1024u+key.VKey);
}
struct Window {
    HWND handle=nullptr;WNDPROC previous=nullptr;
    std::recursive_mutex mutex;ModInputState input;
    std::array<RAWKEYBOARD,raw_key_count> raw_keys{};
    std::bitset<raw_key_count> raw_down,raw_forwarded,raw_latched;
    std::array<unsigned short,256> raw_counts{};
    RAWINPUTHEADER last_header{};
    std::atomic<bool> menu_visible{false},capturing{false},allowed{true};
    std::atomic<std::uint64_t> admission{0};
    bool awaiting_activation=false,background_frame_reset=false;
    RECT game_clip{};bool clip_null=false,cursor_owned=false;POINT saved_position{};
    HCURSOR game_cursor=nullptr;unsigned show_calls=0;
    HWND game_capture=nullptr;
#ifdef EVRM_DEV_HELPER
    std::atomic<bool> dev_guarded{false};
    std::atomic<bool> dev_protected{false};
    std::atomic<std::uint64_t> dev_route_until{0};
    std::atomic<std::uint64_t> dev_exclusion_until{0};
    std::uint64_t dev_preparing_admission=0;
    bool dev_mouse_route=false;
    POINT dev_pointer{};bool dev_pointer_valid=false;
    std::uint64_t dev_until=0,dev_admission=0,dev_last_released=0;
    std::bitset<raw_key_count> dev_down;
    std::array<RAWKEYBOARD,raw_key_count> dev_keys{};
    std::bitset<5> dev_buttons;
    DevVirtualMenu dev_menu;std::atomic<bool> dev_menu_open{false};std::atomic<float> dev_x{0},dev_y{0};bool dev_to_menu=false;unsigned dev_hotkey=0x77;
    std::atomic<std::uint64_t> dev_menu_epoch{1},dev_menu_deadline{0},dev_menu_revision{0};std::atomic<bool> dev_menu_invalidated{false};std::uint64_t dev_menu_action_until=0,dev_menu_consumed_revision=0;
#endif
};
std::atomic<Window*> current{nullptr};
std::atomic<std::uint64_t> next_admission{1};
std::mutex attachment_mutex;
#ifdef EVRM_DEV_HELPER
std::atomic<ModDevMenuSourceProbe> menu_source_probe{nullptr};
void reset_dev_menu(Window& state,std::uint32_t now)noexcept {state.dev_menu.stop(now);state.dev_menu_open=false;state.dev_menu_deadline=0;state.dev_menu_invalidated=false;++state.dev_menu_epoch;}
void menu_deadline(Window& state,std::uint64_t until)noexcept {const auto prior=state.dev_menu_deadline.load();if(!prior||until<prior)state.dev_menu_deadline=until;}
bool menu_source_current(const Window& state)noexcept {
    const auto probe=menu_source_probe.load();if(probe)return probe(state.handle,state.admission.load());
#ifdef EVRM_MOD_INPUT_TESTING
    return true;
#else
    return false;
#endif
}
#endif
UINT close_message=0;
#ifdef EVRM_MOD_INPUT_TESTING
bool test_focus=false,test_destroy_attach=false;std::uint32_t test_time=1;ModInputTestCounters counters;
HWND test_capture=nullptr;
unsigned test_cursor_failure=0;
#endif
bool focused(HWND window)noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    return test_focus&&window!=nullptr;
#else
#ifdef EVRM_DEV_HELPER
    return original_foreground_query&&original_foreground_query()==window;
#else
    return GetForegroundWindow()==window;
#endif
#endif
}
#ifdef EVRM_DEV_HELPER
bool dev_exclusion_active(const Window& state)noexcept {
    return state.dev_protected.load(std::memory_order_acquire)&&GetTickCount64()<state.dev_exclusion_until.load(std::memory_order_acquire);
}
bool dev_route_active(const Window& state)noexcept {
    return dev_exclusion_active(state)&&GetTickCount64()<state.dev_route_until.load(std::memory_order_acquire);
}
HWND WINAPI game_foreground_query()noexcept {
    const auto actual=original_foreground_query?original_foreground_query():nullptr;
    const auto* state=current.load(std::memory_order_acquire);
    // Only the supported game's own IAT query is redirected. No window is
    // activated; helper/observer admission continues to read the real OS.
    if(actual&&state&&dev_route_active(*state))return state->handle;
    return actual;
}
BOOL WINAPI game_cursor_position(LPPOINT point)noexcept {
    auto* state=current.load(std::memory_order_acquire);
    if(point&&state&&dev_route_active(*state))try{
        std::lock_guard<std::recursive_mutex> lock(state->mutex);
        if(state==current.load(std::memory_order_acquire)&&dev_route_active(*state)&&!focused(state->handle)&&state->dev_pointer_valid){auto value=state->dev_pointer;
            if(ClientToScreen(state->handle,&value)){*point=value;return TRUE;}}
    }catch(...){}
    return original_cursor_position?original_cursor_position(point):FALSE;
}
#endif
std::uint32_t message_time()noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    return ++test_time;
#else
    return std::uint32_t(GetMessageTime());
#endif
}
BOOL real_clip(const RECT* rectangle)noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    ++counters.clips;return chained_input[1]?originals.clip(rectangle):TRUE;
#else
    return originals.clip(rectangle);
#endif
}
BOOL real_warp(int x,int y)noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    ++counters.cursor_moves;return chained_input[2]?originals.warp(x,y):TRUE;
#else
    return originals.warp(x,y);
#endif
}
HCURSOR real_cursor(HCURSOR cursor)noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    ++counters.cursor_sets;return chained_input[3]?originals.cursor(cursor):nullptr;
#else
    return originals.cursor(cursor);
#endif
}
void set_menu_arrow()noexcept {
    // The visible F8 cursor belongs to VRM. Kiln may suppress game SetCursor
    // calls. Use our own DLL's USER32 import while VRM owns the cursor.
#ifdef EVRM_MOD_INPUT_TESTING
    ++counters.cursor_sets;
#else
    SetCursor(LoadCursorW(nullptr,MAKEINTRESOURCEW(32512)));
#endif
}
int show_cursor(bool visible)noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    counters.show_balance+=visible?1:-1;return counters.show_balance;
#else
    return ShowCursor(visible);
#endif
}
HWND capture_window()noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    return test_capture;
#else
    return GetCapture();
#endif
}
HWND real_capture(HWND window)noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    const auto before=test_capture;test_capture=window;return chained_input[5]?originals.capture(window):before;
#else
    return originals.capture(window);
#endif
}
BOOL real_release()noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    test_capture=nullptr;return chained_input[6]?originals.release():TRUE;
#else
    return originals.release();
#endif
}
LRESULT real_default(HWND window,UINT message,WPARAM w,LPARAM l)noexcept {
#ifdef EVRM_MOD_INPUT_TESTING
    if(message==WM_INPUT&&owned_packet&&l==reinterpret_cast<LPARAM>(owned_packet)){++counters.cleanups;return 0;}
#endif
    return originals.def(window,message,w,l);
}
UINT owned_read(HRAWINPUT handle,UINT command,LPVOID data,PUINT size,UINT header)noexcept {
    if(!owned_packet||handle!=reinterpret_cast<HRAWINPUT>(const_cast<RAWINPUT*>(owned_packet)))return originals.raw(handle,command,data,size,header);
    if(!size||header!=sizeof(RAWINPUTHEADER)||(command!=RID_INPUT&&command!=RID_HEADER)){
        SetLastError(ERROR_INVALID_PARAMETER);return UINT(-1);}
    const auto count=command==RID_HEADER?UINT(sizeof(RAWINPUTHEADER)):owned_packet->header.dwSize;
    if(count>sizeof(RAWINPUT)||count<sizeof(RAWINPUTHEADER)){SetLastError(ERROR_INVALID_DATA);return UINT(-1);}
    if(!data){*size=count;return 0;}
    if(*size<count){*size=count;SetLastError(ERROR_INSUFFICIENT_BUFFER);return UINT(-1);}
    std::memcpy(data,owned_packet,count);*size=count;return count;
}
UINT WINAPI game_raw(HRAWINPUT handle,UINT command,LPVOID data,PUINT size,UINT header)noexcept{return owned_read(handle,command,data,size,header);}
LRESULT WINAPI game_default(HWND window,UINT message,WPARAM w,LPARAM l)noexcept {
    if(message==WM_INPUT&&owned_packet&&l==reinterpret_cast<LPARAM>(owned_packet))return 0;
    return real_default(window,message,w,l);
}
Window* cursor_owner()noexcept {
    auto* state=current.load(std::memory_order_acquire);
#ifdef EVRM_DEV_HELPER
    if(state&&(state->dev_guarded.load(std::memory_order_acquire)||(state->dev_protected.load()&&!focused(state->handle))))return state;
#endif
    // The game's own cursor requests must stay off the desktop while a
    // visible menu is suspended. Other applications use their own imports.
    return state&&state->menu_visible.load(std::memory_order_acquire)?state:nullptr;
}
BOOL WINAPI game_clip(const RECT* rectangle)noexcept {
    if(auto* state=cursor_owner()){std::lock_guard<std::recursive_mutex> guard(state->mutex);
        state->clip_null=rectangle==nullptr;if(rectangle)state->game_clip=*rectangle;return TRUE;}
    return real_clip(rectangle);
}
BOOL WINAPI game_warp(int x,int y)noexcept {
    if(cursor_owner())return TRUE;
    return real_warp(x,y);
}
HCURSOR WINAPI game_cursor(HCURSOR cursor)noexcept {
    if(auto* state=cursor_owner()){std::lock_guard<std::recursive_mutex> guard(state->mutex);
        const auto previous=state->game_cursor;state->game_cursor=cursor;return previous;}
    return real_cursor(cursor);
}
HWND WINAPI game_capture(HWND window)noexcept {
    if(auto* state=cursor_owner())if(window==state->handle){std::lock_guard<std::recursive_mutex> guard(state->mutex);const auto before=state->game_capture;state->game_capture=window;return before;}
    return real_capture(window);
}
BOOL WINAPI game_release()noexcept {
    if(auto* state=cursor_owner()){std::lock_guard<std::recursive_mutex> guard(state->mutex);state->game_capture=nullptr;return TRUE;}
    return real_release();
}
#ifdef EVRM_DEV_HELPER
BOOL WINAPI game_foreground(HWND window)noexcept {
    if(cursor_owner())return TRUE;
#ifdef EVRM_MOD_INPUT_TESTING
    (void)window;++counters.activation_calls;return TRUE;
#else
    return original_foreground(window);
#endif
}
HWND WINAPI game_active(HWND window)noexcept {
    if(cursor_owner())return nullptr;
#ifdef EVRM_MOD_INPUT_TESTING
    (void)window;++counters.activation_calls;return nullptr;
#else
    return original_active(window);
#endif
}
BOOL WINAPI game_raise(HWND window)noexcept {
    if(cursor_owner())return TRUE;
#ifdef EVRM_MOD_INPUT_TESTING
    (void)window;++counters.activation_calls;return TRUE;
#else
    return original_raise(window);
#endif
}
BOOL WINAPI game_position(HWND window,HWND after,int x,int y,int width,int height,UINT flags)noexcept {
    if(cursor_owner())flags|=SWP_NOACTIVATE|SWP_NOZORDER;
#ifdef EVRM_MOD_INPUT_TESTING
    (void)window;(void)after;(void)x;(void)y;(void)width;(void)height;counters.window_flags=flags;if(!(flags&SWP_NOACTIVATE))++counters.activation_calls;return TRUE;
#else
    return original_position(window,after,x,y,width,height,flags);
#endif
}
BOOL WINAPI game_show(HWND window,int command)noexcept {
    if(cursor_owner()){
        if(command==SW_MINIMIZE||command==SW_SHOWMINIMIZED||command==SW_FORCEMINIMIZE)command=SW_SHOWMINNOACTIVE;
        else if(command!=SW_HIDE)command=SW_SHOWNOACTIVATE;
    }
#ifdef EVRM_MOD_INPUT_TESTING
    (void)window;counters.show_command=command;if(command!=SW_HIDE&&command!=SW_SHOWNOACTIVATE&&command!=SW_SHOWMINNOACTIVE)++counters.activation_calls;return FALSE;
#else
    return original_show(window,command);
#endif
}
#endif
bool image_copy(HMODULE image,std::size_t rva,void* data,std::size_t size,std::size_t limit)noexcept {
    if(rva>limit||size>limit-rva)return false;
    auto at=reinterpret_cast<std::uintptr_t>(image)+rva;const auto end=at+size;
    if(at<reinterpret_cast<std::uintptr_t>(image)||end<at)return false;
    while(at<end){MEMORY_BASIC_INFORMATION memory{};
        if(!VirtualQuery(reinterpret_cast<void*>(at),&memory,sizeof memory)||memory.AllocationBase!=image||memory.Type!=MEM_IMAGE||
            memory.State!=MEM_COMMIT||(memory.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
        const auto next=reinterpret_cast<std::uintptr_t>(memory.BaseAddress)+memory.RegionSize;if(next<=at)return false;at=std::min(end,next);}
    SIZE_T copied=0;return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<std::uint8_t*>(image)+rva,data,size,&copied)&&copied==size;
}
struct Import {void** slot=nullptr;void* expected=nullptr;void* replacement=nullptr;const char* name=nullptr;};
// Keep each observed foreign target mapped until the entire import scan has passed.
struct InputProviderReferences {
    std::array<HMODULE,16> modules{};
    ~InputProviderReferences(){for(auto module:modules)if(module)FreeLibrary(module);}
};
HMODULE hold_input_provider(void* target)noexcept {
    HMODULE held=nullptr;
    const auto address=reinterpret_cast<LPCWSTR>(target);
    if(!target||!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,address,&held))return nullptr;
    MEMORY_BASIC_INFORMATION page{};
    const bool executable=VirtualQuery(target,&page,sizeof page)==sizeof page&&page.AllocationBase==held&&
        page.Type==MEM_IMAGE&&page.State==MEM_COMMIT&&!(page.Protect&(PAGE_GUARD|PAGE_NOACCESS))&&
        (page.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY));
    if(executable)return held;
    FreeLibrary(held);
    return nullptr;
}
void log_input_provider(HMODULE module)noexcept {
    const auto prefix=module==GetModuleHandleW(L"kiln-ui.dll")
        ?"mod-menu.input-provider ready=1 provider=kiln-ui raw/clip/warp=preserved"
        :"mod-menu.input-provider ready=1 provider=loaded-image raw/clip/warp=preserved";
    IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};
    constexpr auto optional_bytes=offsetof(IMAGE_OPTIONAL_HEADER64,SizeOfImage)+sizeof nt.OptionalHeader.SizeOfImage;
    constexpr auto header_bytes=offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+optional_bytes;
    char event[160];
    if(image_copy(module,0,&dos,sizeof dos,sizeof dos)&&dos.e_magic==IMAGE_DOS_SIGNATURE&&
       dos.e_lfanew>=static_cast<LONG>(sizeof dos)&&image_copy(module,std::size_t(dos.e_lfanew),&nt,header_bytes,1024*1024)&&
       nt.Signature==IMAGE_NT_SIGNATURE&&nt.FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64&&
       nt.FileHeader.SizeOfOptionalHeader>=optional_bytes&&nt.OptionalHeader.Magic==IMAGE_NT_OPTIONAL_HDR64_MAGIC&&
       nt.OptionalHeader.SizeOfImage>=std::size_t(dos.e_lfanew)+header_bytes){
        std::snprintf(event,sizeof event,"%s pe-timestamp=0x%08lx image-size=%lu",prefix,nt.FileHeader.TimeDateStamp,nt.OptionalHeader.SizeOfImage);
    }else std::snprintf(event,sizeof event,"%s pe-identity=unavailable",prefix);
    log_event(event);
}
bool initialize_imports(){
    const auto user=GetModuleHandleW(L"user32.dll");const auto image=GetModuleHandleW(nullptr);if(!user||!image)return false;
    originals={procedure_address<Raw>(user,"GetRawInputData"),procedure_address<Clip>(user,"ClipCursor"),
        procedure_address<Warp>(user,"SetCursorPos"),procedure_address<Cursor>(user,"SetCursor"),procedure_address<Def>(user,"DefWindowProcW"),procedure_address<Capture>(user,"SetCapture"),procedure_address<Release>(user,"ReleaseCapture")};
    if(!originals.raw||!originals.clip||!originals.warp||!originals.cursor||!originals.def||!originals.capture||!originals.release)return false;
    IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};
    if(!image_copy(image,0,&dos,sizeof dos,4096)||dos.e_magic!=IMAGE_DOS_SIGNATURE||dos.e_lfanew<0||dos.e_lfanew>1024*1024||
       !image_copy(image,dos.e_lfanew,&nt,sizeof nt,2*1024*1024)||nt.Signature!=IMAGE_NT_SIGNATURE||
       nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC||
       nt.OptionalHeader.SizeOfImage<4096||nt.OptionalHeader.SizeOfImage>128*1024*1024)return false;
    const auto limit=nt.OptionalHeader.SizeOfImage;const auto directory=nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if(!directory.VirtualAddress||directory.Size<sizeof(IMAGE_IMPORT_DESCRIPTOR)||directory.Size>128*1024||
       directory.VirtualAddress>limit||directory.Size>limit-directory.VirtualAddress)return false;
    std::vector<const char*> names={"GetRawInputData","ClipCursor","SetCursorPos","SetCursor","DefWindowProcW","SetCapture","ReleaseCapture"};
    std::vector<void*> expected={reinterpret_cast<void*>(originals.raw),reinterpret_cast<void*>(originals.clip),reinterpret_cast<void*>(originals.warp),reinterpret_cast<void*>(originals.cursor),reinterpret_cast<void*>(originals.def),reinterpret_cast<void*>(originals.capture),reinterpret_cast<void*>(originals.release)};
    std::vector<void*> replacements={reinterpret_cast<void*>(&game_raw),reinterpret_cast<void*>(&game_clip),reinterpret_cast<void*>(&game_warp),reinterpret_cast<void*>(&game_cursor),reinterpret_cast<void*>(&game_default),reinterpret_cast<void*>(&game_capture),reinterpret_cast<void*>(&game_release)};
#ifdef EVRM_DEV_HELPER
    original_foreground_query=procedure_address<ForegroundQuery>(user,"GetForegroundWindow");
    if(!original_foreground_query)return false;
    names.push_back("GetForegroundWindow");expected.push_back(reinterpret_cast<void*>(original_foreground_query));replacements.push_back(reinterpret_cast<void*>(&game_foreground_query));
    original_cursor_position=procedure_address<CursorPosition>(user,"GetCursorPos");
    if(!original_cursor_position)return false;
    names.push_back("GetCursorPos");expected.push_back(reinterpret_cast<void*>(original_cursor_position));replacements.push_back(reinterpret_cast<void*>(&game_cursor_position));
#endif
#if defined(EVRM_DEV_HELPER) && !defined(EVRM_MOD_INPUT_TESTING)
    original_foreground=procedure_address<Foreground>(user,"SetForegroundWindow");original_active=procedure_address<Active>(user,"SetActiveWindow");original_raise=procedure_address<Raise>(user,"BringWindowToTop");
    original_position=procedure_address<Position>(user,"SetWindowPos");original_show=procedure_address<Show>(user,"ShowWindow");
    names.insert(names.end(),{"SetForegroundWindow","SetActiveWindow","BringWindowToTop","SetWindowPos","ShowWindow"});
    expected.insert(expected.end(),{reinterpret_cast<void*>(original_foreground),reinterpret_cast<void*>(original_active),reinterpret_cast<void*>(original_raise),reinterpret_cast<void*>(original_position),reinterpret_cast<void*>(original_show)});
    replacements.insert(replacements.end(),{reinterpret_cast<void*>(&game_foreground),reinterpret_cast<void*>(&game_active),reinterpret_cast<void*>(&game_raise),reinterpret_cast<void*>(&game_position),reinterpret_cast<void*>(&game_show)});
#endif
    std::bitset<14> found;std::vector<Import> pending;InputProviderReferences held;
    auto downstream=expected;decltype(chained_input) chained;std::array<HMODULE,7> providers{};
    for(unsigned d=0;d<128&&std::size_t(d+1)*sizeof(IMAGE_IMPORT_DESCRIPTOR)<=directory.Size;++d){
        IMAGE_IMPORT_DESCRIPTOR descriptor{};if(!image_copy(image,directory.VirtualAddress+d*sizeof descriptor,&descriptor,sizeof descriptor,limit))return false;
        if(!descriptor.Name)break;
        std::array<char,64> library{};if(!image_copy(image,descriptor.Name,library.data(),library.size(),limit)||!std::memchr(library.data(),0,library.size()))return false;
        if(_stricmp(library.data(),"USER32.dll"))continue;
        if(!descriptor.OriginalFirstThunk||!descriptor.FirstThunk)return false;
        for(unsigned n=0;n<2048;++n){IMAGE_THUNK_DATA64 name{},value{};
            const auto source=std::uint64_t(descriptor.OriginalFirstThunk)+n*sizeof name,target=std::uint64_t(descriptor.FirstThunk)+n*sizeof value;
            if(target%alignof(void*))return false;
            if(!image_copy(image,source,&name,sizeof name,limit)||!image_copy(image,target,&value,sizeof value,limit))return false;
            if(!name.u1.AddressOfData)break;
            if(IMAGE_SNAP_BY_ORDINAL64(name.u1.Ordinal))continue;
            std::array<char,96> text{};
            if(name.u1.AddressOfData>UINT32_MAX||!image_copy(image,name.u1.AddressOfData+2,text.data(),text.size(),limit)||!std::memchr(text.data(),0,text.size()))return false;
            for(unsigned k=0;k<names.size();++k)if(!std::strcmp(text.data(),names[k])){
                if(pending.size()>=held.modules.size())return false;
                auto* pointer=reinterpret_cast<void*>(value.u1.Function);
                if(pointer!=expected[k]&&pointer!=replacements[k]) {
                    const auto provider=k<chained.size()?hold_input_provider(pointer):nullptr;
                    if(!provider) {
                        char detail[192];std::snprintf(detail,sizeof detail,"mod-menu.input-import-refused api=%s expected=%p actual=%p",names[k],expected[k],pointer);
                        log_event(detail);return false;
                    }
                    held.modules[pending.size()]=provider;
                    chained[k]=true;providers[k]=provider;
                    downstream[k]=pointer;
                }
                pending.push_back({reinterpret_cast<void**>(reinterpret_cast<std::uint8_t*>(image)+target),pointer,replacements[k],names[k]});found.set(k);
            }
        }
    }
    for(unsigned k=0;k<names.size();++k)if(!found[k])return false;
    for(auto it=held.modules.begin();it!=held.modules.end();++it){
        if(!*it||std::find(held.modules.begin(),it,*it)!=it)continue;
        HMODULE pinned=nullptr;
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                               reinterpret_cast<LPCWSTR>(*it),&pinned)||pinned!=*it)return false;
    }
    // Publish validated downstream targets before any game import can call us.
    originals={reinterpret_cast<Raw>(downstream[0]),reinterpret_cast<Clip>(downstream[1]),
        reinterpret_cast<Warp>(downstream[2]),reinterpret_cast<Cursor>(downstream[3]),
        reinterpret_cast<Def>(downstream[4]),reinterpret_cast<Capture>(downstream[5]),
        reinterpret_cast<Release>(downstream[6])};
    chained_input=chained;
    for(const auto& entry:pending){if(entry.expected==entry.replacement)continue;
        const auto log_failure=[&](const char* operation){
            char detail[192];std::snprintf(detail,sizeof detail,"mod-menu.input-import-install-failed api=%s slot=%p operation=%s",
                entry.name,static_cast<void*>(entry.slot),operation);
            log_event(detail);
        };
        DWORD protection=0;if(!VirtualProtect(entry.slot,sizeof(void*),PAGE_READWRITE,&protection)){
            log_failure("make-writable");return false;
        }
        const auto observed=InterlockedCompareExchangePointer(reinterpret_cast<PVOID volatile*>(entry.slot),entry.replacement,entry.expected);
        DWORD ignored=0;const bool restored=VirtualProtect(entry.slot,sizeof(void*),protection,&ignored)!=FALSE;
        if(observed!=entry.expected||!restored){
            log_failure(observed==entry.expected?"restore-protection":restored?"compare-exchange":"compare-exchange-and-restore-protection");
            return false;
        }
    }
    for(auto it=providers.begin();it!=providers.end();++it)
        if(*it&&std::find(providers.begin(),it,*it)==it)log_input_provider(*it);
    return true;
}
void begin_cursor(Window& state){
    if(state.cursor_owned)return;
#ifdef EVRM_MOD_INPUT_TESTING
    if(test_cursor_failure==1)throw std::runtime_error("injected cursor snapshot failure");
    state.game_clip={0,0,1920,1080};state.saved_position={100,100};state.game_cursor=nullptr;
#else
    CURSORINFO cursor{};cursor.cbSize=sizeof cursor;
    if(!GetClipCursor(&state.game_clip)||!GetCursorPos(&state.saved_position)||!GetCursorInfo(&cursor))throw std::runtime_error("cursor state unavailable");
    state.game_cursor=cursor.hCursor;
#endif
    state.clip_null=false;
    state.cursor_owned=true;state.capturing.store(true,std::memory_order_release);
    state.game_capture=capture_window();if(state.game_capture==state.handle)real_release();
    real_clip(nullptr);set_menu_arrow();
    for(unsigned n=0;n<32;++n){++state.show_calls;const auto visible=show_cursor(true);
#ifdef EVRM_MOD_INPUT_TESTING
        if(test_cursor_failure==2)continue;
#endif
        if(visible>=0)return;}
    throw std::runtime_error("cursor visibility unavailable");
}
void restore_cursor(Window& state,bool normal)noexcept {
    state.capturing.store(false,std::memory_order_release);if(!state.cursor_owned)return;
    state.cursor_owned=false;
    if(normal&&focused(state.handle)){real_clip(state.clip_null?nullptr:&state.game_clip);real_warp(state.saved_position.x,state.saved_position.y);real_cursor(state.game_cursor);if(state.game_capture==state.handle)real_capture(state.handle);}
    else if(capture_window()==state.handle)real_release();
    while(state.show_calls){--state.show_calls;show_cursor(false);}
}
void relay(Window& state,const RAWINPUT& packet)noexcept {
    PacketScope scope(packet);CallWindowProcW(state.previous,state.handle,WM_INPUT,RIM_INPUT,reinterpret_cast<LPARAM>(&packet));
}
#ifdef EVRM_DEV_HELPER
bool window_thread(const Window& state)noexcept{return GetWindowThreadProcessId(state.handle,nullptr)==GetCurrentThreadId();}
void dev_relay(Window& state,const RAWINPUT& packet)noexcept {
    const auto hotkey=state.dev_hotkey;
    if(packet.header.dwType==RIM_TYPEKEYBOARD&&!(packet.data.keyboard.Flags&RI_KEY_BREAK)&&packet.data.keyboard.VKey==hotkey)state.dev_to_menu=true;
    if(state.dev_to_menu){
        if(state.dev_menu_invalidated.load())reset_dev_menu(state,GetTickCount());
        const auto now=GetTickCount();const bool was_open=state.dev_menu.open();
        if(packet.header.dwType==RIM_TYPEKEYBOARD)state.dev_menu.key(packet.data.keyboard.VKey,!(packet.data.keyboard.Flags&RI_KEY_BREAK),now,hotkey);
        else{const auto& mouse=packet.data.mouse;state.dev_menu.relative(mouse.lLastX,mouse.lLastY);
            for(unsigned i=0;i<5;++i)for(unsigned up=0;up<2;++up)if(mouse.usButtonFlags&USHORT((up?2u:1u)<<(2*i)))state.dev_menu.button(i,!up,now);
            if(mouse.usButtonFlags&RI_MOUSE_WHEEL)state.dev_menu.wheel(SHORT(mouse.usButtonData)/WHEEL_DELTA,now);}
        if(was_open!=state.dev_menu.open())++state.dev_menu_epoch;
        const bool hotkey_release=packet.header.dwType==RIM_TYPEKEYBOARD&&packet.data.keyboard.VKey==hotkey&&(packet.data.keyboard.Flags&RI_KEY_BREAK);
        const bool queued_event=packet.header.dwType==RIM_TYPEKEYBOARD||packet.data.mouse.usButtonFlags!=0;
        if(!hotkey_release&&queued_event){
            const bool key_up=packet.header.dwType==RIM_TYPEKEYBOARD&&(packet.data.keyboard.Flags&RI_KEY_BREAK);
            const bool button_up=packet.header.dwType==RIM_TYPEMOUSE&&packet.data.mouse.usButtonFlags&&
                !(packet.data.mouse.usButtonFlags&~USHORT(0x2aa))&&!packet.data.mouse.lLastX&&!packet.data.mouse.lLastY;
            const bool prior_consumed=state.dev_menu_consumed_revision==state.dev_menu_revision.load();
            ++state.dev_menu_revision;
            // Only neutral releases whose preceding presses were already
            // consumed get this bounded cleanup tail. Unseen presses retain
            // their original expiry and can never be revived by a release.
            if((key_up||button_up)&&prior_consumed)state.dev_menu_deadline=std::max(state.dev_menu_action_until,GetTickCount64()+150);
            else menu_deadline(state,state.dev_menu_action_until);
        }
        state.dev_x=state.dev_menu.x();state.dev_y=state.dev_menu.y();state.dev_menu_open.store(state.dev_menu.open());state.dev_route_until=0;return;
    }
    if(packet.header.dwType==RIM_TYPEKEYBOARD){relay(state,packet);return;}
    // This image processes raw relative motion, but buttons and wheel through
    // the legacy message branch. Deliver each kind once, never duplicate it.
    if(packet.data.mouse.lLastX||packet.data.mouse.lLastY){state.dev_pointer_valid=false;auto motion=packet;motion.data.mouse.usButtonFlags=0;motion.data.mouse.usButtonData=0;relay(state,motion);}
    RECT rectangle{};GetClientRect(state.handle,&rectangle);
    const auto pointer=state.dev_pointer_valid?state.dev_pointer:POINT{(rectangle.right-rectangle.left)/2,(rectangle.bottom-rectangle.top)/2};
    const auto point=MAKELPARAM(std::clamp(pointer.x,0L,32767L),std::clamp(pointer.y,0L,32767L));
    const UINT downs[]={WM_LBUTTONDOWN,WM_RBUTTONDOWN,WM_MBUTTONDOWN,WM_XBUTTONDOWN,WM_XBUTTONDOWN};
    const UINT ups[]={WM_LBUTTONUP,WM_RBUTTONUP,WM_MBUTTONUP,WM_XBUTTONUP,WM_XBUTTONUP};
    for(unsigned i=0;i<5;++i)for(unsigned up=0;up<2;++up)if(packet.data.mouse.usButtonFlags&USHORT((up?2u:1u)<<(2*i))){
        const WPARAM which=i>=3?WPARAM(i-2)<<16:0;
        CallWindowProcW(state.previous,state.handle,up?ups[i]:downs[i],which,point);
    }
    for(unsigned horizontal=0;horizontal<2;++horizontal)if(packet.data.mouse.usButtonFlags&(horizontal?RI_MOUSE_HWHEEL:RI_MOUSE_WHEEL))
        CallWindowProcW(state.previous,state.handle,horizontal?WM_MOUSEHWHEEL:WM_MOUSEWHEEL,WPARAM(packet.data.mouse.usButtonData)<<16,point);
}
void dev_stop(Window& state)noexcept {
    if(!state.dev_guarded.load(std::memory_order_acquire))return;
    // Engine events are queued. Keep its virtual target for release handling,
    // with a hard monotonic expiry even if the input thread stops pumping.
    if(state.dev_mouse_route){const auto tail=GetTickCount64()+150;
        state.dev_exclusion_until.store(tail,std::memory_order_release);
        state.dev_route_until.store(tail,std::memory_order_release);}
    // Keep desktop shielding through the final release callbacks.
    for(unsigned identity=0;identity<raw_key_count;++identity)if(state.dev_down[identity]){
        RAWINPUT packet{};packet.header.dwType=RIM_TYPEKEYBOARD;packet.header.dwSize=sizeof(RAWINPUTHEADER)+sizeof(RAWKEYBOARD);
        packet.data.keyboard=state.dev_keys[identity];packet.data.keyboard.Flags|=RI_KEY_BREAK;packet.data.keyboard.Message=WM_KEYUP;
        state.dev_down.reset(identity);dev_relay(state,packet);
    }
    if(state.dev_buttons.any()){
        RAWINPUT packet{};packet.header.dwType=RIM_TYPEMOUSE;packet.header.dwSize=sizeof packet;
        for(unsigned i=0;i<5;++i)if(state.dev_buttons[i])packet.data.mouse.usButtonFlags|=USHORT(2u<<(2*i));
        state.dev_buttons.reset();dev_relay(state,packet);
    }
    state.dev_until=0;state.dev_last_released=state.dev_admission;state.dev_admission=0;state.dev_guarded.store(false,std::memory_order_release);
    state.dev_mouse_route=false;
    state.dev_to_menu=false;
}
bool dev_packet(Window& state,const RAWINPUT& packet)noexcept {
    if(packet.header.dwType==RIM_TYPEKEYBOARD){
        if(packet.header.dwSize!=sizeof(RAWINPUTHEADER)+sizeof(RAWKEYBOARD))return false;
        const auto& key=packet.data.keyboard;const auto identity=raw_identity(key);
        if(!key.VKey||key.VKey>=256||identity>=raw_key_count||(key.Flags&~(RI_KEY_BREAK|RI_KEY_E0|RI_KEY_E1)))return false;
        const bool down=!(key.Flags&RI_KEY_BREAK);
        if(key.Message!=UINT(down?WM_KEYDOWN:WM_KEYUP)||down==state.dev_down[identity])return false;
        if(down&&state.dev_down.count()>=4)return false;
        if(down&&key.VKey==state.dev_hotkey&&(state.dev_down.any()||state.dev_buttons.any()))return false;
        state.dev_keys[identity]=key;state.dev_down[identity]=down;return true;
    }
    if(packet.header.dwType!=RIM_TYPEMOUSE||packet.header.dwSize!=sizeof packet)return false;
    const auto& mouse=packet.data.mouse;const auto flags=mouse.usButtonFlags;
    if(mouse.usFlags!=MOUSE_MOVE_RELATIVE||mouse.lLastX<-4096||mouse.lLastX>4096||mouse.lLastY<-4096||mouse.lLastY>4096||
       (flags&~USHORT(0x0fff))||((flags&RI_MOUSE_WHEEL)&&(flags&RI_MOUSE_HWHEEL)))return false;
    const auto wheel=SHORT(mouse.usButtonData);
    if(flags&(RI_MOUSE_WHEEL|RI_MOUSE_HWHEEL)){if(!wheel||wheel<-1200||wheel>1200||wheel%WHEEL_DELTA)return false;}
    else if(mouse.usButtonData)return false;
    auto buttons=state.dev_buttons;
    for(unsigned i=0;i<5;++i){const auto down=bool(flags&(1u<<(2*i))),up=bool(flags&(2u<<(2*i)));
        if((down&&up)||(down&&buttons[i])||(up&&!buttons[i]))return false;
        if(down)buttons.set(i);if(up)buttons.reset(i);
    }
    state.dev_buttons=buttons;return true;
}
#endif
void release_raw_keys(Window& state)noexcept {
    state.raw_latched|=state.raw_down;
    for(unsigned identity=0;identity<raw_key_count;++identity)if(state.raw_forwarded[identity]){
        RAWINPUT packet{};packet.header=state.last_header;packet.header.dwType=RIM_TYPEKEYBOARD;packet.header.dwSize=sizeof(RAWINPUTHEADER)+sizeof(RAWKEYBOARD);
        packet.data.keyboard=state.raw_keys[identity];packet.data.keyboard.Flags|=RI_KEY_BREAK;packet.data.keyboard.Message=WM_KEYUP;relay(state,packet);
    }
    state.raw_forwarded.reset();
}
void releases(Window& state,const ModInputTransition& change)noexcept {
    if(change.opened||change.closed||change.release_keys.any()||change.release_buttons.any())release_raw_keys(state);
    for(unsigned key=0;key<256;++key)if(change.release_keys[key]){
        CallWindowProcW(state.previous,state.handle,WM_KEYUP,key,(LPARAM(1)<<31)|(LPARAM(1)<<30));
    }
    if(change.release_buttons.any()){
        RAWINPUT packet{};packet.header=state.last_header;packet.header.dwType=RIM_TYPEMOUSE;packet.header.dwSize=sizeof packet;
        for(unsigned button=0;button<5;++button)if(change.release_buttons[button])packet.data.mouse.usButtonFlags|=USHORT(2u<<(2*button));
        relay(state,packet);
        const UINT messages[]={WM_LBUTTONUP,WM_RBUTTONUP,WM_MBUTTONUP,WM_XBUTTONUP,WM_XBUTTONUP};
        for(unsigned button=0;button<5;++button)if(change.release_buttons[button])CallWindowProcW(state.previous,state.handle,messages[button],button>=3?WPARAM(button-2)<<16:0,0);
    }
}
void apply(Window& state,const ModInputTransition& change,bool normal=true){
    releases(state,change);
    if(change.opened){state.menu_visible=true;begin_cursor(state);}
    if(change.closed){state.menu_visible=false;restore_cursor(state,normal);}
}
void lose_focus(Window& state,std::uint32_t time)noexcept {
    const auto change=state.input.focus_lost(time);
    releases(state,change);
    restore_cursor(state,false);
    if(state.menu_visible){
        state.raw_down.reset();state.raw_latched.reset();state.raw_counts.fill(0);
    }
}
void resume_menu(Window& state,std::uint32_t time){
    std::bitset<256> keys;std::bitset<5> buttons;
#ifndef EVRM_MOD_INPUT_TESTING
    for(unsigned key=0;key<keys.size();++key)keys[key]=(GetAsyncKeyState(int(key))&0x8000)!=0;
    constexpr unsigned mouse_keys[]={VK_LBUTTON,VK_RBUTTON,VK_MBUTTON,VK_XBUTTON1,VK_XBUTTON2};
    for(unsigned n=0;n<buttons.size();++n)buttons[n]=keys[mouse_keys[n]];
    // The focus notification may be synchronous. Its GetMessageTime() can
    // precede mouse or keyboard messages still queued from the former focus.
    time=GetTickCount();
#endif
    state.input.resume(time,keys,buttons);
    begin_cursor(state);
}
bool raw_packet(LPARAM l,RAWINPUT& packet)noexcept {
    UINT size=sizeof packet;const auto read=owned_read(reinterpret_cast<HRAWINPUT>(l),RID_INPUT,&packet,&size,sizeof(RAWINPUTHEADER));
    if(read==UINT(-1)||read>sizeof packet||read<sizeof(RAWINPUTHEADER)||packet.header.dwSize!=read)return false;
    return (packet.header.dwType==RIM_TYPEKEYBOARD&&read>=sizeof(RAWINPUTHEADER)+sizeof(RAWKEYBOARD))||
        (packet.header.dwType==RIM_TYPEMOUSE&&read>=sizeof(RAWINPUTHEADER)+sizeof(RAWMOUSE));
}
ModInputTransition button_event(Window& state,unsigned code,bool down,std::uint32_t time)noexcept {
    POINT point{};if(GetCursorPos(&point)&&ScreenToClient(state.handle,&point))return state.input.button(code,down,time,float(point.x),float(point.y));
    return state.input.button(code,down,time);
}
LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM w,LPARAM l)noexcept {
    auto* state=static_cast<Window*>(GetPropW(window,property_name));
    if(!state)return DefWindowProcW(window,message,w,l);
    try{
        std::lock_guard<std::recursive_mutex> guard(state->mutex);const auto time=message_time();
#ifdef EVRM_DEV_HELPER
        if(state->dev_menu_open.load()&&(message==WM_NCDESTROY||focused(window)))reset_dev_menu(*state,time);
        if(state->dev_guarded.load(std::memory_order_acquire)&&(message==WM_NCDESTROY||focused(window)||GetTickCount64()>=state->dev_until))dev_stop(*state);
        if(state->dev_preparing_admission&&(message==WM_NCDESTROY||focused(window)||!dev_exclusion_active(*state))){
            state->dev_last_released=state->dev_preparing_admission;state->dev_preparing_admission=0;
            state->dev_route_until.store(0,std::memory_order_release);state->dev_exclusion_until.store(0,std::memory_order_release);}
#endif
#if defined(EVRM_DEV_HELPER) && !defined(EVRM_MOD_INPUT_TESTING)
        if(dev_helper_message(window,message,w,l))return 0;
#endif
#ifdef EVRM_DEV_HELPER
        // A virtual controller never adopts physical input from the user's
        // foreground application. Owned events go directly to the prior proc.
        if((dev_exclusion_active(*state)||state->dev_menu_open.load())&&!focused(window)){
            if(message==WM_INPUT)return real_default(window,message,w,l);
            if((message>=WM_KEYFIRST&&message<=WM_KEYLAST)||(message>=WM_MOUSEFIRST&&message<=WM_MOUSELAST))return 0;
        }
#endif
        if(message==close_message){
            if(l&&std::uint64_t(l)!=state->admission.load(std::memory_order_acquire))return 0;
#ifdef EVRM_DEV_HELPER
            reset_dev_menu(*state,time);
#endif
            if(w)state->allowed.store(false,std::memory_order_release);
            state->menu_visible=false;apply(*state,state->input.close(time));return 0;}
        if(message==WM_KILLFOCUS||(message==WM_ACTIVATEAPP&&!w)||(message==WM_ACTIVATE&&LOWORD(w)==WA_INACTIVE)||message==WM_NCDESTROY){
            state->awaiting_activation=true;
            lose_focus(*state,time);
            if(message==WM_NCDESTROY){state->menu_visible=false;state->allowed=false;RemovePropW(window,property_name);auto* expected=state;current.compare_exchange_strong(expected,nullptr);}
            return CallWindowProcW(state->previous,window,message,w,l);
        }
        const bool foreground=focused(window);
        if(message==WM_SETFOCUS||(message==WM_ACTIVATEAPP&&w)||(message==WM_ACTIVATE&&LOWORD(w)!=WA_INACTIVE))state->awaiting_activation=false;
        if(state->menu_visible){
            if(!foreground&&state->input.open())lose_focus(*state,time);
            const bool sink=message==WM_INPUT&&GET_RAWINPUT_CODE_WPARAM(w)==RIM_INPUTSINK;
            if(foreground&&!state->awaiting_activation&&!state->input.open()&&!sink){
                // Deactivation can dispatch nested messages before Windows
                // finishes changing foreground. Resume only on actual return.
                bool returning=message==WM_SETFOCUS||(message==WM_ACTIVATEAPP&&w);
#ifndef EVRM_MOD_INPUT_TESTING
                returning=returning||GetFocus()==window;
#endif
                if(returning)resume_menu(*state,time);
            }
            if(!state->input.open()||sink){
                if(message==WM_INPUT)return real_default(window,message,w,l);
                if((message>=WM_KEYFIRST&&message<=WM_KEYLAST)||(message>=WM_MOUSEFIRST&&message<=WM_MOUSELAST)||message==WM_UNICHAR)return 0;
                if(message==WM_SETCURSOR)return TRUE;
            }
        }
        const auto hotkey=state->allowed.load(std::memory_order_acquire)&&foreground?mod_settings_snapshot().hotkey:0x1000u;
        if(message==WM_INPUT){RAWINPUT packet{};
            if(raw_packet(l,packet)){
                state->last_header=packet.header;
                if(packet.header.dwType==RIM_TYPEKEYBOARD){const auto key=packet.data.keyboard.VKey;const bool down=!(packet.data.keyboard.Flags&RI_KEY_BREAK);
                    const auto identity=raw_identity(packet.data.keyboard);
                    if(identity==raw_key_count)return CallWindowProcW(state->previous,window,message,w,l);
                    const bool previous=state->raw_down[identity];
                    if(down&&!previous){state->raw_keys[identity]=packet.data.keyboard;state->raw_down.set(identity);++state->raw_counts[virtual_key(key)];}
                    const auto logical=virtual_key(previous?state->raw_keys[identity].VKey:key);
                    if(!down&&previous){state->raw_down.reset(identity);if(state->raw_counts[logical])--state->raw_counts[logical];}
                    const bool latched=state->raw_latched[identity];
                    const auto change=state->input.key(logical,state->raw_counts[logical]!=0,time,hotkey);apply(*state,change);
                    const bool suppress=change.suppress||latched||state->raw_latched[identity];
                    if(!down){state->raw_latched.reset(identity);state->raw_forwarded.reset(identity);}
                    else if(!suppress)state->raw_forwarded.set(identity);
                    if(suppress)return real_default(window,message,w,l);
                }else{
                    const bool all_suppressed=state->input.motion(time).suppress;
                    bool suppressed=all_suppressed;auto filtered=packet;
                    for(unsigned button=0;button<5;++button)for(unsigned release=0;release<2;++release){const auto flag=USHORT((release?2u:1u)<<(2*button));
                        if(!(packet.data.mouse.usButtonFlags&flag))continue;
                        const auto change=button_event(*state,button,!release,time);apply(*state,change);
                        if(change.suppress){filtered.data.mouse.usButtonFlags&=USHORT(~flag);suppressed=true;}}
                    if(packet.data.mouse.usButtonFlags&(RI_MOUSE_WHEEL|RI_MOUSE_HWHEEL)){
                        const auto delta=SHORT(packet.data.mouse.usButtonData)/float(WHEEL_DELTA);
                        const auto change=state->input.wheel(packet.data.mouse.usButtonFlags&RI_MOUSE_HWHEEL?delta:0,packet.data.mouse.usButtonFlags&RI_MOUSE_WHEEL?delta:0,time);
                        apply(*state,change);if(change.suppress){filtered.data.mouse.usButtonFlags&=USHORT(~(RI_MOUSE_WHEEL|RI_MOUSE_HWHEEL));suppressed=true;}}
                    if(suppressed){if(!all_suppressed&&!state->input.open()&&!state->capturing.load(std::memory_order_acquire))relay(*state,filtered);
                        return real_default(window,message,w,l);}
                }
            }else if(state->input.open())return real_default(window,message,w,l);
        }
        if(message==WM_KEYDOWN||message==WM_KEYUP||message==WM_SYSKEYDOWN||message==WM_SYSKEYUP){
            const auto key=virtual_key(unsigned(w));const bool down=message==WM_KEYDOWN||message==WM_SYSKEYDOWN;
            const auto change=state->input.key(key,down||(key<256&&state->raw_counts[key]),time,hotkey);apply(*state,change);
            if(change.suppress)return 0;
        }
        unsigned button=0;bool down=false,is_button=true;
        switch(message){case WM_LBUTTONDOWN:case WM_LBUTTONDBLCLK:down=true;break;case WM_LBUTTONUP:break;
        case WM_RBUTTONDOWN:case WM_RBUTTONDBLCLK:button=1;down=true;break;case WM_RBUTTONUP:button=1;break;
        case WM_MBUTTONDOWN:case WM_MBUTTONDBLCLK:button=2;down=true;break;case WM_MBUTTONUP:button=2;break;
        case WM_XBUTTONDOWN:case WM_XBUTTONDBLCLK:button=HIWORD(w)==XBUTTON1?3:4;down=true;break;case WM_XBUTTONUP:button=HIWORD(w)==XBUTTON1?3:4;break;
        default:is_button=false;break;}
        if(is_button){const auto change=button_event(*state,button,down,time);apply(*state,change);if(change.suppress)return message==WM_XBUTTONDOWN||message==WM_XBUTTONUP?TRUE:0;}
        if(message==WM_MOUSEWHEEL||message==WM_MOUSEHWHEEL){const auto delta=SHORT(HIWORD(w))/float(WHEEL_DELTA);
            const auto change=state->input.wheel(message==WM_MOUSEHWHEEL?delta:0,message==WM_MOUSEWHEEL?delta:0,time);apply(*state,change);if(change.suppress)return 0;}
        if(state->input.open()){
            if(message==WM_SETCURSOR){set_menu_arrow();return TRUE;}
            if(message==WM_MOUSEMOVE||message==WM_CHAR||message==WM_SYSCHAR||message==WM_UNICHAR||message==WM_INPUT_DEVICE_CHANGE)return 0;
        }
        return CallWindowProcW(state->previous,window,message,w,l);
    }catch(...){
        std::lock_guard<std::recursive_mutex> guard(state->mutex);state->menu_visible=false;state->input.close(message_time());restore_cursor(*state,false);state->allowed=false;
        static std::atomic_flag logged=ATOMIC_FLAG_INIT;
        if(!logged.test_and_set(std::memory_order_relaxed))log_event("mod-menu.input-unavailable reason=window-procedure-exception");
        return real_default(window,message,w,l);
    }
}
}
bool mod_input_attach(HWND window,std::uint64_t* admission)noexcept {
    try{
        std::lock_guard<std::mutex> attach(attachment_mutex);DWORD process=0;
        if(!window||!IsWindow(window)||!GetWindowThreadProcessId(window,&process)||process!=GetCurrentProcessId()||GetAncestor(window,GA_ROOT)!=window)return false;
        if(auto* state=current.load(std::memory_order_acquire)){
            if(state->handle!=window)return false;
            if(GetWindowLongPtrW(window,GWLP_WNDPROC)!=reinterpret_cast<LONG_PTR>(&procedure)){mod_input_request_close(window);return false;}
            const auto token=next_admission.fetch_add(1,std::memory_order_relaxed);state->admission.store(token,std::memory_order_release);
#ifdef EVRM_DEV_HELPER
            state->dev_menu_open=false;state->dev_menu_deadline=0;++state->dev_menu_epoch;state->dev_menu_invalidated=true;
#endif
            state->allowed=true;if(admission)*admission=token;
#if defined(EVRM_DEV_HELPER) && !defined(EVRM_MOD_INPUT_TESTING)
            dev_helper_attach(window);
#endif
            return true;
        }
        HMODULE pinned=nullptr;if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&procedure),&pinned))return false;
        static std::once_flag once;static bool imports_ready=false;std::call_once(once,[]{
            const auto start=std::chrono::steady_clock::now();imports_ready=initialize_imports();
            const auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
            char detail[160];std::snprintf(detail,sizeof detail,"mod-menu.input-init ready=%u validation-us=%lld chained=%u",imports_ready?1u:0u,
                static_cast<long long>(us),unsigned(chained_input.count()));log_event(detail);
        });
        if(!imports_ready){log_event("mod-menu.input-unavailable reason=game-imports");return false;}
        if(!close_message)close_message=RegisterWindowMessageW(L"EnshroudedVRM.CloseMenu.1");
        if(!close_message)return false;
        if(GetPropW(window,property_name))return false;
        auto state=std::make_unique<Window>();state->handle=window;state->previous=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window,GWLP_WNDPROC));
        state->admission.store(next_admission.fetch_add(1,std::memory_order_relaxed),std::memory_order_release);
        if(!state->previous||!SetPropW(window,property_name,state.get()))return false;
        // Publish retained ownership before the callback becomes reachable. A
        // concurrent WM_NCDESTROY may clear it during SetWindowLongPtr itself.
        auto* retained=state.release();current.store(retained,std::memory_order_release);
        SetLastError(0);const auto previous=SetWindowLongPtrW(window,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(&procedure));
        if(!previous){RemovePropW(window,property_name);auto* expected=retained;current.compare_exchange_strong(expected,nullptr);return false;}
        retained->previous=reinterpret_cast<WNDPROC>(previous);
#ifdef EVRM_MOD_INPUT_TESTING
        if(test_destroy_attach)DestroyWindow(window);
#endif
        const bool active=current.load(std::memory_order_acquire)==retained&&IsWindow(window);
        if(active&&admission)*admission=retained->admission.load(std::memory_order_acquire);
#if defined(EVRM_DEV_HELPER) && !defined(EVRM_MOD_INPUT_TESTING)
        if(active)dev_helper_attach(window);
#endif
        return active;
    }catch(...){
        static std::atomic_flag logged=ATOMIC_FLAG_INIT;
        if(!logged.test_and_set(std::memory_order_relaxed))log_event("mod-menu.input-unavailable reason=attach-exception");
        return false;
    }
}
bool mod_input_open(HWND window)noexcept {
    auto* state=current.load(std::memory_order_acquire);if(!state||state->handle!=window)return false;
    return state->menu_visible.load(std::memory_order_acquire)
#ifdef EVRM_DEV_HELPER
        ||state->dev_menu_open.load(std::memory_order_acquire)
#endif
        ;
}
std::uint64_t mod_input_admission(HWND window)noexcept {
    auto* state=current.load(std::memory_order_acquire);return state&&state->handle==window?state->admission.load(std::memory_order_acquire):0;
}
void mod_input_request_close(HWND window,std::uint64_t admission)noexcept {if(window&&close_message)PostMessageW(window,close_message,0,LPARAM(admission));}
void mod_input_retire(HWND window,std::uint64_t admission)noexcept {if(window&&close_message)PostMessageW(window,close_message,1,LPARAM(admission));}
ModInputFrame mod_input_drain(HWND window)noexcept {
    ModInputFrame result;auto* state=current.load(std::memory_order_acquire);if(!state||state->handle!=window)return result;
    try{
        std::lock_guard<std::recursive_mutex> guard(state->mutex);
#ifdef EVRM_DEV_HELPER
        if(state->dev_menu_invalidated.load())reset_dev_menu(*state,GetTickCount());
        if(state->dev_menu_open.load()&&(!menu_source_current(*state)||(state->dev_menu_deadline.load()&&GetTickCount64()>=state->dev_menu_deadline.load())))reset_dev_menu(*state,GetTickCount());
        result.window=window;result.admission=state->admission.load();result.virtual_menu=state->dev_menu_open.load()&&!focused(window);
        result.menu_epoch=state->dev_menu_epoch.load();
        result.menu_revision=state->dev_menu_revision.load();
        if(result.virtual_menu){RECT rectangle{};GetClientRect(window,&rectangle);state->dev_menu.viewport(float(rectangle.right),float(rectangle.bottom));
            result.input=state->dev_menu.drain();result.open=state->dev_menu.open();result.x=state->dev_menu.x();result.y=state->dev_menu.y();}
        else
#endif
        {
            result.open=state->menu_visible.load();result.input=state->input.drain();
            if(result.open&&(!state->input.open()||!focused(window))){
                // Focus can change before the window thread sees its message.
                // Never replay old clicks or read the other app's mouse here.
                result.input.count=state->background_frame_reset?0:1;result.input.events[0]={ModInputEventKind::Reset};
                state->background_frame_reset=true;
                result.x=result.y=-std::numeric_limits<float>::max();
            }else if(result.open){
                state->background_frame_reset=false;
                POINT point{};if(GetCursorPos(&point)&&ScreenToClient(window,&point)){result.x=float(point.x);result.y=float(point.y);}
            }
        }
        if(!result.open)return result;
        using Dpi=UINT(WINAPI*)(HWND);const auto dpi=procedure_address<Dpi>(GetModuleHandleW(L"user32.dll"),"GetDpiForWindow");
        if(dpi)result.dpi=std::clamp(dpi(window)/96.f,1.f,3.f);
    }catch(...){mod_input_request_close(window);}
    return result;
}
#ifdef EVRM_DEV_HELPER
bool mod_input_dev_prepare(HWND window,std::uint64_t admission)noexcept {
    auto* state=current.load(std::memory_order_acquire);
    if(!state||state->handle!=window||!window_thread(*state))return false;
    try{std::lock_guard<std::recursive_mutex> guard(state->mutex);
        if(!admission||state->admission.load()!=admission||!state->allowed.load()||
           state->dev_guarded.load()||focused(window)||state->menu_visible.load()||state->raw_forwarded.any()||
           dev_exclusion_active(*state))return false;
        state->dev_preparing_admission=admission;state->dev_last_released=0;state->dev_protected.store(true);
        state->dev_route_until.store(0,std::memory_order_release);
        state->dev_exclusion_until.store(GetTickCount64()+1000,std::memory_order_release);return true;
    }catch(...){return false;}
}
bool mod_input_dev_begin(HWND window,std::uint64_t admission,std::uint64_t now,std::uint64_t until,bool route_mouse,std::uint64_t menu_until)noexcept {
    auto* state=current.load(std::memory_order_acquire);
    if(!state||state->handle!=window||!window_thread(*state))return false;
    try{std::lock_guard<std::recursive_mutex> guard(state->mutex);
        if(state->dev_menu_invalidated.load())reset_dev_menu(*state,GetTickCount());
        if(!admission||state->admission.load()!=admission||!state->allowed.load()||
           state->dev_guarded.load()||focused(window)||state->menu_visible.load()||state->raw_forwarded.any()||
           until<=now||until-now>5000||(menu_until&&(menu_until<=now||menu_until>until)))return false;
        if(route_mouse){if(state->dev_preparing_admission!=admission||!dev_exclusion_active(*state))return false;}
        else if(dev_exclusion_active(*state))return false;
        state->dev_until=until;state->dev_admission=admission;state->dev_last_released=0;state->dev_protected.store(true);
        state->dev_preparing_admission=0;state->dev_mouse_route=route_mouse;state->dev_to_menu=state->dev_menu.open();state->dev_hotkey=mod_settings_snapshot().hotkey;
        state->dev_menu_action_until=GetTickCount64()+std::min<std::uint64_t>((menu_until?menu_until:until)-now,2000);
        if(route_mouse){const auto expiry=GetTickCount64()+std::min<std::uint64_t>(until-now,5000);
            state->dev_exclusion_until.store(expiry,std::memory_order_release);
            state->dev_route_until.store(expiry,std::memory_order_release);}
        state->dev_guarded.store(true,std::memory_order_release);return true;
    }catch(...){return false;}
}
bool mod_input_dev_deliver(HWND window,std::uint64_t admission,const RAWINPUT& packet,std::uint64_t now)noexcept {
    auto* state=current.load(std::memory_order_acquire);
    if(!state||state->handle!=window||!window_thread(*state))return false;
    try{std::lock_guard<std::recursive_mutex> guard(state->mutex);
        if(!admission||state->admission.load()!=admission||state->dev_admission!=admission||!state->dev_guarded.load())return false;
        if(now>=state->dev_until||focused(window)||!state->allowed.load()){dev_stop(*state);return false;}
        if(!dev_packet(*state,packet))return false;
        dev_relay(*state,packet);return true;
    }catch(...){return false;}
}
bool mod_input_dev_end(HWND window,std::uint64_t admission)noexcept {
    auto* state=current.load(std::memory_order_acquire);
    if(!state||state->handle!=window||!window_thread(*state)||!admission)return false;
    try{std::lock_guard<std::recursive_mutex> guard(state->mutex);
        if(state->dev_guarded.load()&&state->dev_admission==admission){dev_stop(*state);return true;}
        if(!state->dev_guarded.load()&&state->dev_preparing_admission==admission){
            state->dev_route_until.store(0,std::memory_order_release);state->dev_exclusion_until.store(0,std::memory_order_release);
            state->dev_preparing_admission=0;state->dev_last_released=admission;return true;}
        return !state->dev_guarded.load()&&state->dev_last_released==admission;
    }catch(...){return false;}
}
bool mod_input_dev_pointer(HWND window,std::uint64_t admission,int x,int y,std::uint64_t now)noexcept {
    auto* state=current.load(std::memory_order_acquire);
    if(!state||state->handle!=window||!window_thread(*state))return false;
    try{std::lock_guard<std::recursive_mutex> guard(state->mutex);RECT rectangle{};
        if(!admission||state->admission.load()!=admission||state->dev_admission!=admission||!state->dev_guarded.load()||!state->dev_mouse_route)return false;
        if(now>=state->dev_until||focused(window)||!state->allowed.load()){dev_stop(*state);return false;}
        if(!GetClientRect(window,&rectangle)||x<0||y<0||x>=rectangle.right||y>=rectangle.bottom)return false;
        state->dev_pointer={x,y};state->dev_pointer_valid=true;
        CallWindowProcW(state->previous,window,WM_MOUSEMOVE,0,MAKELPARAM(x,y));return true;
    }catch(...){return false;}
}
bool mod_input_dev_protect(HWND window)noexcept {
    auto* state=current.load();if(!state||state->handle!=window)return false;
    state->dev_protected.store(true);return true;
}
HWND mod_input_dev_actual_foreground()noexcept {return original_foreground_query?original_foreground_query():nullptr;}
bool mod_input_dev_menu_open(HWND window)noexcept {const auto* state=current.load();return state&&state->handle==window&&state->dev_menu_open.load();}
std::array<float,2> mod_input_dev_menu_pointer(HWND window)noexcept {const auto* state=current.load();return state&&state->handle==window?std::array<float,2>{state->dev_x.load(),state->dev_y.load()}:std::array<float,2>{};}
bool mod_input_dev_menu_set(HWND window,std::uint64_t admission,bool open)noexcept {
    auto* state=current.load();if(!state||state->handle!=window||!window_thread(*state))return false;
    try{std::lock_guard<std::recursive_mutex> lock(state->mutex);
        if(state->dev_menu_invalidated.load())reset_dev_menu(*state,GetTickCount());
        if(!admission||state->admission!=admission||focused(window)||state->menu_visible.load()||state->dev_guarded.load()||!state->allowed.load())return false;
        RECT rectangle{};if(open&&(!GetClientRect(window,&rectangle)||rectangle.right<=0||rectangle.bottom<=0))return false;
        if(open)state->dev_menu.viewport(float(rectangle.right),float(rectangle.bottom));
        const bool was_open=state->dev_menu.open();state->dev_menu.set_open(open,GetTickCount(),mod_settings_snapshot().hotkey);
        if(was_open!=state->dev_menu.open()){++state->dev_menu_epoch;state->dev_menu_deadline=0;}
        state->dev_menu_open=state->dev_menu.open();return state->dev_menu.open()==open;
    }catch(...){return false;}
}
bool mod_input_dev_menu_point(HWND window,std::uint64_t admission,int x,int y)noexcept {
    auto* state=current.load();if(!state||state->handle!=window||!window_thread(*state))return false;
    try{std::lock_guard<std::recursive_mutex> lock(state->mutex);RECT rectangle{};
        if(!admission||state->admission!=admission||focused(window)||!state->dev_menu.open()||!GetClientRect(window,&rectangle)||x<0||y<0||x>=rectangle.right||y>=rectangle.bottom)return false;
        state->dev_menu.viewport(float(rectangle.right),float(rectangle.bottom));if(!state->dev_menu.point(float(x),float(y)))return false;
        state->dev_x=state->dev_menu.x();state->dev_y=state->dev_menu.y();return true;}catch(...){return false;}
}
bool mod_input_dev_menu_click(HWND window,std::uint64_t admission,int x,int y,std::uint64_t deadline)noexcept {
    if(!mod_input_dev_menu_point(window,admission,x,y))return false;auto* state=current.load();
    try{std::lock_guard<std::recursive_mutex> lock(state->mutex);const auto now=GetTickCount64();if(!deadline)deadline=now+250;
        if(deadline<=now||deadline-now>250)return false;
        state->dev_menu.button(0,true,DWORD(now));state->dev_menu.button(0,false,DWORD(now));++state->dev_menu_revision;menu_deadline(*state,deadline);return true;}catch(...){return false;}
}
void mod_input_dev_menu_source_probe(ModDevMenuSourceProbe probe)noexcept {menu_source_probe.store(probe);}
bool mod_input_dev_menu_frame_current(HWND window,std::uint64_t admission,std::uint64_t epoch)noexcept {
    const auto* state=current.load();if(!state||state->handle!=window||!admission||!epoch||state->admission.load()!=admission||state->dev_menu_epoch.load()!=epoch||!state->dev_menu_open.load())return false;
    const auto deadline=state->dev_menu_deadline.load();return (!deadline||GetTickCount64()<deadline)&&menu_source_current(*state);
}
void mod_input_dev_menu_consumed(HWND window,std::uint64_t admission,std::uint64_t epoch,std::uint64_t revision)noexcept {
    auto* state=current.load();if(!state||!mod_input_dev_menu_frame_current(window,admission,epoch))return;
    try{std::unique_lock<std::recursive_mutex> lock(state->mutex,std::try_to_lock);
        if(lock.owns_lock()&&mod_input_dev_menu_frame_current(window,admission,epoch)&&state->dev_menu_revision.load()==revision){
            state->dev_menu_consumed_revision=revision;if(!state->dev_menu.held())state->dev_menu_deadline=0;}}catch(...){}
}
void mod_input_dev_menu_stop(HWND window)noexcept {
    auto* state=current.load();if(!state||state->handle!=window||!window_thread(*state))return;
    try{std::lock_guard<std::recursive_mutex> lock(state->mutex);reset_dev_menu(*state,GetTickCount());}catch(...){}
}
#endif
#ifdef EVRM_MOD_INPUT_TESTING
void mod_input_test_focus(bool value)noexcept {test_focus=value;}
void mod_input_test_destroy_during_attach(bool value)noexcept {test_destroy_attach=value;}
void mod_input_test_cursor_failure(unsigned value)noexcept {test_cursor_failure=value;}
void mod_input_test_raw(HWND window,const RAWINPUT& packet)noexcept {PacketScope scope(packet);SendMessageW(window,WM_INPUT,RIM_INPUT,reinterpret_cast<LPARAM>(&packet));}
ModInputTestCounters mod_input_test_counters()noexcept {return counters;}
HWND mod_input_test_capture()noexcept {return test_capture;}
#ifdef EVRM_DEV_HELPER
void mod_input_test_window_effects(HWND window)noexcept {
    game_foreground(window);game_active(window);game_raise(window);game_position(window,HWND_TOP,0,0,800,600,SWP_SHOWWINDOW);game_show(window,SW_SHOW);
}
#endif
#endif
}
