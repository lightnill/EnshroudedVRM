#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "mod_input_state.hpp"
namespace evrm {
// Bind only HWNDs obtained from successful Vulkan Win32 surface creation.
bool mod_input_attach(HWND,std::uint64_t* admission=nullptr)noexcept;
bool mod_input_open(HWND)noexcept;
std::uint64_t mod_input_admission(HWND)noexcept;
void mod_input_request_close(HWND,std::uint64_t admission=0)noexcept;
void mod_input_retire(HWND,std::uint64_t admission=0)noexcept;
struct ModInputFrame {ModInputBatch input;bool open=false;float x=0,y=0,dpi=1;
#ifdef EVRM_DEV_HELPER
    bool virtual_menu=false;HWND window=nullptr;std::uint64_t admission=0,menu_epoch=0,menu_revision=0;
#endif
};
ModInputFrame mod_input_drain(HWND)noexcept;
#ifdef EVRM_DEV_HELPER
// Development-only raw target. Calls run on the owning window thread; no OS
// input/focus state is synthesized. Deadline uses the target's monotonic clock.
// Mouse routing requires preparation first. The caller must observe the native
// queue drained while physical input is excluded before beginning that lease.
bool mod_input_dev_prepare(HWND,std::uint64_t admission)noexcept;
bool mod_input_dev_begin(HWND,std::uint64_t admission,std::uint64_t now_ms,std::uint64_t until_ms,bool route_mouse=false,std::uint64_t menu_until_ms=0)noexcept;
bool mod_input_dev_deliver(HWND,std::uint64_t admission,const RAWINPUT&,std::uint64_t now_ms)noexcept;
bool mod_input_dev_pointer(HWND,std::uint64_t admission,int x,int y,std::uint64_t now_ms)noexcept;
bool mod_input_dev_end(HWND,std::uint64_t admission)noexcept;
bool mod_input_dev_protect(HWND)noexcept;
// Always reads Windows itself, bypassing the game-only routing query shim.
HWND mod_input_dev_actual_foreground()noexcept;
bool mod_input_dev_menu_open(HWND)noexcept;
std::array<float,2> mod_input_dev_menu_pointer(HWND)noexcept;
bool mod_input_dev_menu_set(HWND,std::uint64_t admission,bool open)noexcept;
bool mod_input_dev_menu_point(HWND,std::uint64_t admission,int x,int y)noexcept;
bool mod_input_dev_menu_click(HWND,std::uint64_t admission,int x,int y,std::uint64_t deadline_ms=0)noexcept;
using ModDevMenuSourceProbe=bool(*)(HWND,std::uint64_t)noexcept;
void mod_input_dev_menu_source_probe(ModDevMenuSourceProbe)noexcept;
bool mod_input_dev_menu_frame_current(HWND,std::uint64_t admission,std::uint64_t menu_epoch)noexcept;
void mod_input_dev_menu_consumed(HWND,std::uint64_t admission,std::uint64_t menu_epoch,std::uint64_t menu_revision)noexcept;
void mod_input_dev_menu_stop(HWND)noexcept;
#endif
#ifdef EVRM_MOD_INPUT_TESTING
struct ModInputTestCounters {unsigned cursor_moves=0,clips=0,cursor_sets=0,cleanups=0,activation_calls=0,window_flags=0;int show_balance=0,show_command=0;};
void mod_input_test_focus(bool)noexcept;
void mod_input_test_destroy_during_attach(bool)noexcept;
void mod_input_test_cursor_failure(unsigned)noexcept;
void mod_input_test_raw(HWND,const RAWINPUT&)noexcept;
ModInputTestCounters mod_input_test_counters()noexcept;
HWND mod_input_test_capture()noexcept;
#ifdef EVRM_DEV_HELPER
void mod_input_test_window_effects(HWND)noexcept;
#endif
#endif
}
