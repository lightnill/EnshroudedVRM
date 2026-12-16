#include "mod_menu.hpp"
#include "../vendor/imgui/imgui.h"
#include "../vendor/imgui/imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
namespace evrm {
namespace {
#include "mod_menu_font.generated.inl"
ImVec4 rgb(unsigned color,bool linear){
    const auto component=[&](unsigned value){const float c=value/255.f;return linear?(c<=.04045f?c/12.92f:std::pow((c+.055f)/1.055f,2.4f)):c;};
    return {component((color>>16)&255),component((color>>8)&255),component(color&255),1};
}
ModMenuRect last_rect(){const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return {a.x,a.y,b.x,b.y};}
ImU32 color(ImGuiCol index){return ImGui::GetColorU32(index);}
void row(const char* label,const char* value,float width){
    const auto left=ImGui::GetCursorPosX();ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),"%s",label);
    ImGui::SameLine();ImGui::SetCursorPosX(left+std::max(0.f,width-ImGui::CalcTextSize(value).x));ImGui::TextUnformatted(value);
}
bool slider(const char* label,const char* id,unsigned& value,unsigned low,unsigned high,const char* suffix,float width,ModMenuRect* rectangle){
    char text[32]{};std::snprintf(text,sizeof text,"%u%s",value,suffix);row(label,text,width);
    ImGui::SetNextItemWidth(width);int next=int(value);const bool changed=ImGui::SliderInt(id,&next,int(low),int(high),"",ImGuiSliderFlags_NoInput);
    if(rectangle)*rectangle=last_rect();
    if(changed)value=unsigned(next);
    return changed;
}
ImGuiKey key(unsigned code){
    switch(code){case 9:return ImGuiKey_Tab;case 13:return ImGuiKey_Enter;case 27:return ImGuiKey_Escape;case 32:return ImGuiKey_Space;
    case 33:return ImGuiKey_PageUp;case 34:return ImGuiKey_PageDown;case 35:return ImGuiKey_End;case 36:return ImGuiKey_Home;
    case 37:return ImGuiKey_LeftArrow;case 38:return ImGuiKey_UpArrow;case 39:return ImGuiKey_RightArrow;case 40:return ImGuiKey_DownArrow;
    case 45:return ImGuiKey_Insert;case 46:return ImGuiKey_Delete;
    case 16:case 160:case 161:return ImGuiKey_LeftShift;case 17:case 162:case 163:return ImGuiKey_LeftCtrl;
    case 18:case 164:case 165:return ImGuiKey_LeftAlt;default:return ImGuiKey_None;}
}
}
void configure_mod_menu(float dpi,bool srgb){
    auto& io=ImGui::GetIO();io.IniFilename=nullptr;io.LogFilename=nullptr;io.ConfigFlags=ImGuiConfigFlags_NavEnableKeyboard|ImGuiConfigFlags_NoMouseCursorChange;
    io.BackendPlatformName="evrm-win32";dpi=std::clamp(dpi,1.f,3.f);ImFontConfig font;font.SizePixels=18*dpi;
    font.FontDataOwnedByAtlas=false;io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(mod_menu_font),sizeof mod_menu_font,font.SizePixels,&font);
    io.FontGlobalScale=1/dpi;
    ImGui::StyleColorsDark();auto& style=ImGui::GetStyle();
    style.WindowPadding={24,24};style.WindowRounding=14;style.WindowBorderSize=1;style.FrameRounding=6;
    style.FramePadding={10,5};style.ItemSpacing={10,10};style.GrabMinSize=14;style.GrabRounding=5;style.DisabledAlpha=.5f;
    for(int n=0;n<ImGuiCol_COUNT;++n)style.Colors[n]=rgb(0x62676b,srgb);
    style.Colors[ImGuiCol_Text]=rgb(0xe9ebed,srgb);style.Colors[ImGuiCol_TextDisabled]=rgb(0x9b9fa4,srgb);
    style.Colors[ImGuiCol_WindowBg]=rgb(0x172126,srgb);style.Colors[ImGuiCol_ChildBg]=style.Colors[ImGuiCol_WindowBg];
    style.Colors[ImGuiCol_PopupBg]=style.Colors[ImGuiCol_WindowBg];
    style.Colors[ImGuiCol_Border]=rgb(0x3b444a,srgb);style.Colors[ImGuiCol_Separator]=style.Colors[ImGuiCol_Border];
    style.Colors[ImGuiCol_FrameBg]=rgb(0x30393f,srgb);style.Colors[ImGuiCol_FrameBgHovered]=rgb(0x41494f,srgb);style.Colors[ImGuiCol_FrameBgActive]=rgb(0x52595e,srgb);
    style.Colors[ImGuiCol_Button]=rgb(0x263037,srgb);style.Colors[ImGuiCol_ButtonHovered]=rgb(0x354047,srgb);style.Colors[ImGuiCol_ButtonActive]=rgb(0x444e55,srgb);
    style.Colors[ImGuiCol_CheckMark]=rgb(0xf0f0f0,srgb);style.Colors[ImGuiCol_SliderGrab]=rgb(0xb7b9bc,srgb);
    style.Colors[ImGuiCol_SliderGrabActive]=rgb(0xffffff,srgb);style.Colors[ImGuiCol_NavCursor]=rgb(0xffffff,srgb);
    style.Colors[ImGuiCol_ScrollbarBg]=style.Colors[ImGuiCol_WindowBg];style.Colors[ImGuiCol_ScrollbarGrab]=rgb(0x4f575c,srgb);
    style.Colors[ImGuiCol_ScrollbarGrabHovered]=rgb(0x879096,srgb);style.Colors[ImGuiCol_ScrollbarGrabActive]=rgb(0xb7b9bc,srgb);
}
void feed_mod_menu_input(const ModInputBatch& batch,float x,float y,ModMenuPlacement& placement,float dpi){
    auto& io=ImGui::GetIO();
    bool positioned=false;
    for(std::size_t n=0;n<batch.count&&n<batch.events.size();++n)positioned|=batch.events[n].kind==ModInputEventKind::Button&&batch.events[n].positioned;
    if(!positioned)io.AddMousePosEvent(x,y);
    for(std::size_t n=0;n<batch.count&&n<batch.events.size();++n){const auto& e=batch.events[n];
        if(e.kind==ModInputEventKind::Reset){placement.dragging=false;ImGui::ClearActiveID();
            for(int code=ImGuiKey_NamedKey_BEGIN;code<ImGuiKey_NamedKey_END;++code)ImGui::SetKeyOwner(ImGuiKey(code),ImGuiKeyOwner_NoOwner);
            io.ClearEventsQueue();io.ClearInputKeys();io.ClearInputMouse();if(!positioned)io.AddMousePosEvent(x,y);}
        else if(e.kind==ModInputEventKind::Button&&e.code<5){if(e.positioned)io.AddMousePosEvent(e.x/dpi,e.y/dpi);io.AddMouseButtonEvent(e.code,e.down);}
        else if(e.kind==ModInputEventKind::Wheel)io.AddMouseWheelEvent(e.x,e.y);
        else if(e.kind==ModInputEventKind::Key){const auto mapped=key(e.code);if(mapped!=ImGuiKey_None)io.AddKeyEvent(mapped,e.down);
            if(e.code==16||e.code==160||e.code==161)io.AddKeyEvent(ImGuiMod_Shift,e.down);
            if(e.code==17||e.code==162||e.code==163)io.AddKeyEvent(ImGuiMod_Ctrl,e.down);
            if(e.code==18||e.code==164||e.code==165)io.AddKeyEvent(ImGuiMod_Alt,e.down);}
    }
    if(positioned)io.AddMousePosEvent(x,y);
}
const char* mod_remote_voice_status(const ModSettings& settings,const ModMenuStatus& status)noexcept {
    if(!settings.remote_voice_enabled)return "Off";
    switch(status.remote_voice){
        case RemoteVoiceState::Ready:return "Ready";
        case RemoteVoiceState::Declined:return "Declined";
        case RemoteVoiceState::Unavailable:return "Unavailable";
        default:return "Starting";
    }
}
const char* mod_voice_status(const ModSettings& settings,const ModMenuStatus& status)noexcept {
    if(!settings.voice_enabled)return "Off";
    if(status.starting)return "Starting";
    if(settings.voice_source==VoiceInputSource::Microphone){
        if(status.microphone==MicrophoneState::AccessDenied)return "Microphone access denied";
        if(status.microphone==MicrophoneState::NoDevice)return "Microphone not found";
        if(status.microphone==MicrophoneState::Unavailable)return "Microphone unavailable";
    }
    switch(status.voice){case VoiceActivity::Talking:return "Talking";case VoiceActivity::Quiet:return "Listening";
        case VoiceActivity::UnsupportedSource:return "Voice to viseme unavailable";
        default:return settings.voice_source==VoiceInputSource::Microphone?"Waiting for microphone":"Waiting for game voice";}
}
bool draw_mod_menu(ModSettings& settings,const ModMenuStatus& status,bool& expanded,bool& close,ModMenuPlacement& placement,ModMenuLayout* layout,AvatarMenuAction* action,DebugReportAction* report_action,bool background){
    if(action)*action={};
    if(report_action)*report_action={};
    const auto& io=ImGui::GetIO();const float width=std::max(96.f,std::min(504.f,io.DisplaySize.x-24));
    if(ImGui::IsMouseClicked(0))placement.dragging=false;
    const bool has_players=status.avatar&&status.avatar->players&&!status.avatar->players->empty();
    const float wanted_height=(expanded?(settings.voice_source==VoiceInputSource::Microphone?860.f:764.f):420.f)+
        (status.avatar?(placement.appearance_expanded?650.f:240.f)+(!status.avatar->replacement_enabled?60.f:0.f):0.f)+
        (has_players?180.f:0.f)+
        (status.avatar&&status.avatar->material_correction_count?100.f:0.f)+
        (status.report&&status.report->phase==DebugReportPhase::Preview?510.f:174.f);
    const float height=std::max(80.f,std::min(wanted_height,io.DisplaySize.y-24));
    if(!placement.initialized){placement.x=(io.DisplaySize.x-width)*.5f;placement.y=(io.DisplaySize.y-height)*.5f;placement.initialized=true;}
    if(placement.dragging){if(io.MouseDown[0]&&ImGui::IsMousePosValid(&io.MousePos)){placement.x=io.MousePos.x-placement.grab_x;placement.y=io.MousePos.y-placement.grab_y;}
        else placement.dragging=false;}
    placement.x=std::clamp(placement.x,8.f,std::max(8.f,io.DisplaySize.x-width-8));
    placement.y=std::clamp(placement.y,8.f,std::max(8.f,io.DisplaySize.y-height-8));
    ImGui::SetNextWindowPos({placement.x,placement.y},ImGuiCond_Always);
    ImGui::SetNextWindowSize({width,height},ImGuiCond_Always);
    const auto flags=ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoResize|ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoCollapse|ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("EnshroudedVRM##mod-menu",nullptr,flags);bool changed=false;const float inner=std::max(48.f,ImGui::GetContentRegionAvail().x);
    if(layout){*layout={};layout->width=width;layout->height=height;}
    const auto origin=ImGui::GetCursorPos();
    ImGui::InvisibleButton("move-menu",{std::max(1.f,inner-42),34});
    if(ImGui::IsItemActivated()){placement.dragging=true;placement.grab_x=io.MousePos.x-placement.x;placement.grab_y=io.MousePos.y-placement.y;}
    if(layout)layout->title=last_rect();
    ImGui::SetCursorPos(origin);ImGui::SetWindowFontScale(1.25f);ImGui::TextUnformatted("EnshroudedVRM");ImGui::SetWindowFontScale(1);
    ImGui::SetCursorPos({origin.x+inner-30,origin.y-2});if(ImGui::InvisibleButton("close-menu",{30,30},ImGuiButtonFlags_EnableNav))close=true;
    if(layout)layout->close=last_rect();
    auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();auto* draw=ImGui::GetWindowDrawList();
    const auto cross=color(ImGui::IsItemHovered()?ImGuiCol_Text:ImGuiCol_TextDisabled);
    draw->AddLine({a.x+10,a.y+10},{b.x-10,b.y-10},cross,1.6f);draw->AddLine({a.x+10,b.y-10},{b.x-10,a.y+10},cross,1.6f);
    ImGui::SetCursorPos({origin.x,origin.y+46});ImGui::Separator();ImGui::Dummy({0,4});
    ImGui::TextUnformatted("Debug report");
    const DebugReportStatus empty_report;const auto& report=status.report?*status.report:empty_report;const auto phase=report.phase;
    const auto emit_report=[&](DebugReportActionKind kind){if(report_action){report_action->kind=kind;report_action->job=report.job;report_action->image_id=report.image_id;}};
    const bool idle=phase==DebugReportPhase::Idle||phase==DebugReportPhase::Complete||phase==DebugReportPhase::Partial||phase==DebugReportPhase::Failed||phase==DebugReportPhase::Cancelled;
    if(idle){
        if(ImGui::Button("Create debug report",{inner,32})){emit_report(DebugReportActionKind::Begin);if(report_action)report_action->include_image=placement.report_include_image;placement.report_include_image=false;}
        if(layout)layout->report_create=last_rect();
        ImGui::Checkbox("Screenshot (preview before including)",&placement.report_include_image);
        if(layout)layout->report_image=last_rect();
    }else if(phase==DebugReportPhase::Preview){
        ImGui::TextWrapped("Check this image for names, chat or other private details.");
        if(status.report_texture&&report.preview&&report.preview->width&&report.preview->height){
            const auto scale=std::min(inner/float(report.preview->width),240.f/float(report.preview->height));
            ImGui::Image(ImTextureID(status.report_texture),{report.preview->width*scale,report.preview->height*scale});
            if(layout)layout->report_preview_visible=ImGui::IsItemVisible();
        }else ImGui::TextUnformatted("Preparing image preview...");
        ImGui::BeginDisabled(!report.preview_presented||!status.report_texture);
        if(ImGui::Button("Include this screenshot",{inner,30}))emit_report(DebugReportActionKind::IncludePreview);
        if(layout)layout->report_include=last_rect();
        ImGui::EndDisabled();
        if(ImGui::Button("Save without screenshot",{inner,30}))emit_report(DebugReportActionKind::SaveTextOnly);
        if(layout)layout->report_text=last_rect();
    }else ImGui::TextUnformatted(phase==DebugReportPhase::Writing||phase==DebugReportPhase::Finalizing?"Saving report...":"Collecting report details...");
    if(!idle&&phase!=DebugReportPhase::Finalizing){if(ImGui::Button("Cancel report"))emit_report(DebugReportActionKind::Cancel);if(layout)layout->report_cancel=last_rect();}
    if(phase==DebugReportPhase::Complete||phase==DebugReportPhase::Partial){
        ImGui::TextWrapped("%s",phase==DebugReportPhase::Partial?"Saved; some details were unavailable.":"Report saved locally.");
        if(!report.filename.empty())ImGui::TextWrapped("%s",report.filename.c_str());
        ImGui::BeginDisabled(background);if(ImGui::Button("Open reports folder"))emit_report(DebugReportActionKind::OpenFolder);ImGui::EndDisabled();
        if(layout)layout->report_folder=last_rect();
    }else if(phase==DebugReportPhase::Failed)ImGui::TextWrapped("Report could not be saved. Check free space and folder permissions, then retry.");
    else if(phase==DebugReportPhase::Cancelled)ImGui::TextUnformatted("Report cancelled.");
    ImGui::SetWindowFontScale(.75f);ImGui::TextWrapped("Includes runtime and game logs. Review the ZIP for personal details before sharing privately. No automatic upload.");ImGui::SetWindowFontScale(1);
    ImGui::Separator();ImGui::Dummy({0,4});
    if(ImGui::InvisibleButton("voice-to-viseme",{inner,72},ImGuiButtonFlags_EnableNav)){settings.voice_enabled=!settings.voice_enabled;changed=true;}
    if(layout)layout->voice=last_rect();
    a=ImGui::GetItemRectMin();b=ImGui::GetItemRectMax();
    draw->AddRectFilled(a,b,color(ImGui::IsItemHovered()?ImGuiCol_ButtonHovered:ImGuiCol_Button),9);
    if(ImGui::IsItemFocused())draw->AddRect(a,b,color(ImGuiCol_NavCursor),9,0,1);
    draw->PushClipRect({a.x+12,a.y},{b.x-84,b.y},true);draw->AddText({a.x+16,a.y+13},color(ImGuiCol_Text),"Voice to viseme");
    draw->AddText({a.x+16,a.y+41},color(ImGuiCol_TextDisabled),settings.voice_source==VoiceInputSource::Microphone?"Follow local microphone":"Follow game voice");draw->PopClipRect();
    const ImVec2 toggle={b.x-64,a.y+23};draw->AddRectFilled(toggle,{toggle.x+48,toggle.y+26},color(settings.voice_enabled?ImGuiCol_SliderGrab:ImGuiCol_FrameBgHovered),13);
    draw->AddCircleFilled({toggle.x+(settings.voice_enabled?35.f:13.f),toggle.y+13},9,color(settings.voice_enabled?ImGuiCol_WindowBg:ImGuiCol_TextDisabled));
    ImGui::Dummy({0,2});row("Source",settings.voice_source==VoiceInputSource::Microphone?"Local microphone":"Game voice chat",inner);row("Voice",mod_voice_status(settings,status),inner);
    const char* detail=settings.voice_source==VoiceInputSource::Microphone?"Works offline using the selected microphone.":"Uses your game's outgoing voice.";
    if(settings.voice_source==VoiceInputSource::Game&&settings.voice_enabled&&status.voice==VoiceActivity::Waiting)detail="Voice chat needs an online-capable session.";
    if(status.mouth==ModMouthSupport::NoAvatar)detail="Load an avatar to animate its mouth.";
    else if(status.mouth==ModMouthSupport::NoShapes)detail="This avatar has no supported mouth shapes.";
    else if(status.mouth==ModMouthSupport::Partial)detail="Some mouth shapes are missing.";
    else if(status.mouth==ModMouthSupport::Unavailable)detail="Avatar mouth animation is unavailable.";
    ImGui::SetWindowFontScale(.8f);ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),"%s",detail);ImGui::SetWindowFontScale(1);
    ImGui::Dummy({0,2});
    if(ImGui::Checkbox("Lip-sync for other players",&settings.remote_voice_enabled))changed=true;
    if(layout)layout->remote_voice=last_rect();
    const auto* remote_status=mod_remote_voice_status(settings,status);
    if(settings.remote_voice_enabled&&status.remote_voice==RemoteVoiceState::Declined)
        ImGui::TextWrapped("%s - restart to retry.",remote_status);
    else if(settings.remote_voice_enabled&&status.remote_voice==RemoteVoiceState::Unavailable)
        ImGui::TextWrapped("%s - retrying on speech.",remote_status);
    else{
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),a.x-ImGui::GetWindowPos().x+inner-ImGui::CalcTextSize(remote_status).x));
        ImGui::TextUnformatted(remote_status);
    }
    if(ImGui::Button(expanded?"-  Adjust mouth movement":"+  Adjust mouth movement",{inner,36}))expanded=!expanded;
    if(layout)layout->expand=last_rect();
    if(expanded){
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),"Audio source");
        if(ImGui::RadioButton("Game voice",settings.voice_source==VoiceInputSource::Game)){settings.voice_source=VoiceInputSource::Game;changed=true;}
        if(layout)layout->source_game=last_rect();
        if(inner>=380)ImGui::SameLine();
        if(ImGui::RadioButton("Local microphone",settings.voice_source==VoiceInputSource::Microphone)){settings.voice_source=VoiceInputSource::Microphone;changed=true;}
        if(layout)layout->source_microphone=last_rect();
        if(settings.voice_source==VoiceInputSource::Microphone){
            const auto selected_storage=settings.microphone_device;
            const auto& selected=selected_storage?*selected_storage:microphone_device_id(settings);
            const char* label=selected.empty()?"Windows default":"Selected microphone unavailable";
            if(status.microphones)for(const auto& device:status.microphones->devices)if(device.id==selected)label=device.name.c_str();
            ImGui::SetNextItemWidth(inner);const bool opened=ImGui::BeginCombo("##microphone-device",label);
            if(layout)layout->microphone_device=last_rect();
            if(opened){
                if(ImGui::Selectable("Windows default",selected.empty())){settings.microphone_device.reset();changed=true;}
                if(layout)layout->default_device=last_rect();
                bool first=true;
                if(status.microphones)for(const auto& device:status.microphones->devices){
                    ImGui::PushID(device.id.c_str());
                    if(ImGui::Selectable(device.name.c_str(),selected==device.id)){settings.microphone_device=std::make_shared<const std::string>(device.id);changed=true;}
                    if(layout&&first)layout->first_device=last_rect();
                    first=false;ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::SetWindowFontScale(.75f);ImGui::TextWrapped("Independent of game mute and push-to-talk. Turn Voice to viseme Off to stop listening.");ImGui::SetWindowFontScale(1);
        }
        ImGui::Dummy({0,2});ImGui::BeginDisabled(!settings.voice_enabled&&!settings.remote_voice_enabled);
        changed|=slider("Mouth strength","##mouth-strength",settings.strength,0,100,"%",inner,layout?&layout->strength:nullptr);
        ImGui::Dummy({0,2});changed|=slider("Sensitivity","##sensitivity",settings.sensitivity,0,100,"%",inner,layout?&layout->sensitivity:nullptr);
        ImGui::Dummy({0,2});changed|=slider("Smoothing","##smoothing",settings.smoothing_ms,20,140," ms",inner,layout?&layout->smoothing:nullptr);
        ImGui::EndDisabled();
    }
    if(status.avatar){
        const auto& avatar=*status.avatar;
        const auto emit=[&](AvatarActionKind kind){if(action){action->kind=kind;action->fingerprint=avatar.fingerprint;action->subject=avatar.subject;}};
        ImGui::Dummy({0,3});ImGui::Separator();
        if(has_players){
            ImGui::TextUnformatted("Player");
            const char* selected_label="You";
            for(const auto& player:*avatar.players)if(player.subject==avatar.subject){selected_label=player.label.c_str();break;}
            ImGui::SetNextItemWidth(inner);
            const bool players=ImGui::BeginCombo("##avatar-player",selected_label);
            if(layout)layout->player=last_rect();
            if(players){
                for(std::size_t n=0;n<avatar.players->size();++n){
                    const auto& player=(*avatar.players)[n];const bool selected=player.subject==avatar.subject;
                    ImGui::PushID(int(n));const auto text_pos=ImGui::GetCursorScreenPos();
                    // Labels are display-only: neither private subjects nor names enter widget IDs.
                    if(ImGui::Selectable("##player-choice",selected,0,{0,ImGui::GetTextLineHeight()})){
                        if(action){*action={};action->kind=AvatarActionKind::SelectPlayer;action->subject=player.subject;}
                    }
                    if(layout&&n==1)layout->second_player=last_rect();
                    if(selected)ImGui::SetItemDefaultFocus();
                    auto* player_draw=ImGui::GetWindowDrawList();player_draw->PushClipRect(ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),true);
                    ImGui::RenderText(text_pos,player.label.c_str(),nullptr,false);player_draw->PopClipRect();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::SetWindowFontScale(.75f);
            ImGui::TextWrapped("Models are visible on this PC. Other players start with no replacement.");
            if(!avatar.subject.empty())ImGui::TextWrapped("Audio source controls your voice. Mouth adjustments apply to all players.");
            ImGui::SetWindowFontScale(1);
        }
        ImGui::TextUnformatted("Avatar");
        bool original=!avatar.replacement_enabled;
        ImGui::BeginDisabled(!avatar.preferences_loaded);
        if(ImGui::Checkbox("No model replacement",&original)){emit(AvatarActionKind::SetReplacementEnabled);if(action)action->replacement_enabled=!original;}
        if(layout)layout->replacement_toggle=last_rect();
        ImGui::EndDisabled();
        if(original){ImGui::SetWindowFontScale(.8f);ImGui::TextWrapped("Original game character active. Your VRM and shader settings are remembered.");ImGui::SetWindowFontScale(1);}
        ImGui::BeginDisabled(original||!avatar.preferences_loaded);
        ImGui::SetNextItemWidth(std::max(48.f,inner-100));
        const bool models=ImGui::BeginCombo("##avatar-model",avatar.name.empty()?"Choose a VRM model":avatar.name.c_str());
        if(layout)layout->model=last_rect();
        if(models){
            if(avatar.choices){
                const auto& choices=*avatar.choices;
                auto selected=choices.end();
                if(ImGui::IsWindowAppearing()&&!avatar.path.empty())
                    selected=std::find_if(choices.begin(),choices.end(),[&](const auto& choice){return choice.path==avatar.path;});
                const auto selected_index=static_cast<std::size_t>(selected-choices.begin());
                // Clipper counts are signed; INT_MAX itself means an unknown length.
                constexpr auto max_range=static_cast<std::size_t>(std::numeric_limits<int>::max()-1);
                for(std::size_t first=0;first<choices.size();){
                    const auto count=std::min(choices.size()-first,max_range);
                    ImGui::PushID(static_cast<int>(first/max_range));
                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(count),ImGui::GetTextLineHeightWithSpacing());
                    if(selected_index>=first&&selected_index<first+count)
                        clipper.IncludeItemByIndex(static_cast<int>(selected_index-first));
                    while(clipper.Step())for(int row=clipper.DisplayStart;row<clipper.DisplayEnd;++row){
                        const auto n=first+row;
                        const auto& choice=choices[n];const bool active=choice.path==avatar.path;
                        ImGui::PushID(row);
                        if(ImGui::Selectable(choice.name.c_str(),active,0,{0,ImGui::GetTextLineHeight()})){
                            emit(AvatarActionKind::SelectModel);if(action)action->path=choice.path;
                        }
                        if(active)ImGui::SetItemDefaultFocus();
                        if(ImGui::IsItemHovered())ImGui::SetTooltip("%s",choice.path.c_str());
                        if(layout&&n==1)layout->second_model=last_rect();
                        ImGui::PopID();
                    }
                    ImGui::PopID();
                    first+=count;
                }
            }
            ImGui::EndCombo();
        }
        if(inner>=160)ImGui::SameLine();
        ImGui::BeginDisabled(background);if(ImGui::Button("Browse...",{inner>=160?90.f:inner,0})){emit(AvatarActionKind::Browse);close=true;}ImGui::EndDisabled();
        if(layout)layout->browse=last_rect();
        if(ImGui::Button("Refresh list"))emit(AvatarActionKind::RefreshCatalogue);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Refreshes the current list. After Forget all models, use Browse to add models back.");
        if(layout)layout->refresh_models=last_rect();
        const bool busy=avatar.state==AvatarLoadState::Loading||avatar.state==AvatarLoadState::Preparing||avatar.state==AvatarLoadState::Choosing;
        if(busy){ImGui::SameLine();if(ImGui::Button("Cancel"))emit(AvatarActionKind::CancelLoad);if(layout)layout->cancel_model=last_rect();}
        const char* state=avatar.state==AvatarLoadState::Loading?"Loading model...":avatar.state==AvatarLoadState::Preparing?"Preparing model...":avatar.state==AvatarLoadState::Choosing?"Choosing a model...":nullptr;
        ImGui::SetWindowFontScale(.8f);
        if(state)ImGui::TextWrapped("%s",state);
        if(!avatar.error.empty())ImGui::TextWrapped("%s",avatar.error.c_str());
        if(avatar.save_failed)ImGui::TextWrapped("Avatar preferences or model list could not be saved.");
        if(avatar.retained_cpu_buffer_bytes){
            constexpr double mib=1024.0*1024.0;
            ImGui::Text("Decoded textures: %.1f MiB",double(avatar.decoded_texture_bytes)/mib);
            ImGui::Text("CPU buffers (estimate): %.1f MiB",double(avatar.retained_cpu_buffer_bytes)/mib);
            if(ImGui::IsItemHovered())ImGui::SetTooltip("Includes decoded textures and retained mesh/rig buffers. Excludes text and allocator overhead, temporary decoding, GPU memory and other process memory.");
        }
        ImGui::SetWindowFontScale(1);
        ImGui::EndDisabled();
        if(avatar.material_correction_count){
            ImGui::SetWindowFontScale(.8f);
            ImGui::TextWrapped("Loaded model: %llu material value%s clamped to supported bounds.",static_cast<unsigned long long>(avatar.material_correction_count),avatar.material_correction_count==1?"":"s");
            if(ImGui::CollapsingHeader("Material correction details",ImGuiTreeNodeFlags_NoAutoOpenOnLog)){
                const auto count=avatar.material_corrections?std::min<std::uint64_t>(avatar.material_correction_count,avatar.material_corrections->size()):0;
                for(std::size_t i=0;i<count;++i)ImGui::TextWrapped("%s",(*avatar.material_corrections)[i].c_str());
                if(avatar.material_correction_count>count)ImGui::TextWrapped("%llu additional corrections omitted.",static_cast<unsigned long long>(avatar.material_correction_count-count));
            }
            ImGui::SetWindowFontScale(1);
        }
        ImGui::BeginDisabled(!avatar.preferences_loaded);
        if(ImGui::Button("Forget all models"))emit(AvatarActionKind::ForgetAllModels);
        if(layout)layout->forget_models=last_rect();
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Clears this list only. Loaded avatars, settings and files are kept. Use Browse to add a model again.");
        ImGui::EndDisabled();
        ImGui::BeginDisabled(original);
        if(ImGui::Button(placement.appearance_expanded?"-  Appearance presets":"+  Appearance presets",{inner,36}))placement.appearance_expanded=!placement.appearance_expanded;
        if(layout)layout->appearance=last_rect();
        if(placement.appearance_expanded){
            if(has_players){ImGui::SetWindowFontScale(.75f);ImGui::TextWrapped("Appearance presets are shared by players using this model.");ImGui::SetWindowFontScale(1);}
            if(!avatar.preferences_loaded)ImGui::TextUnformatted("Loading appearance preferences...");
            const bool valid=!avatar.fingerprint.empty()&&avatar.preferences_loaded;ImGui::BeginDisabled(!valid);
            const auto whole=avatar.profile?canonical_avatar_preset(avatar.profile->whole):AvatarShaderPreset::MToon;
            const auto preset_label=[](AvatarShaderPreset value){switch(value){
                case AvatarShaderPreset::Enhanced:return "Extended Fast Gloss";case AvatarShaderPreset::Fast:return "Minimal";
                case AvatarShaderPreset::Matte:return "Extended Fast Matte";case AvatarShaderPreset::NillToon:case AvatarShaderPreset::MToon:return "MToon";
                case AvatarShaderPreset::NillToonOutline:case AvatarShaderPreset::MToonOutline:return "MToon + Outline";default:return "Auto";}};
            ImGui::TextUnformatted("Whole model");ImGui::SetNextItemWidth(inner);
            const bool presets=ImGui::BeginCombo("##whole-preset",preset_label(whole));
            if(layout)layout->whole=last_rect();
            if(presets){
                const auto choose=[&](AvatarShaderPreset preset,ModMenuRect* rect){
                    if(ImGui::Selectable(preset_label(preset),whole==preset)){emit(AvatarActionKind::SetWholePreset);if(action)action->preset=preset;}
                    if(rect)*rect=last_rect();};
                choose(AvatarShaderPreset::MToon,layout?&layout->whole_mtoon:nullptr);
                choose(AvatarShaderPreset::MToonOutline,layout?&layout->whole_mtoon_outline:nullptr);
                choose(AvatarShaderPreset::Enhanced,layout?&layout->whole_enhanced:nullptr);
                choose(AvatarShaderPreset::Matte,layout?&layout->whole_matte:nullptr);
                choose(AvatarShaderPreset::Fast,layout?&layout->whole_fast:nullptr);
                choose(AvatarShaderPreset::GameLighting,layout?&layout->whole_game:nullptr);
                ImGui::EndCombo();
            }
            if(placement.material_model!=avatar.fingerprint){placement.material_model=avatar.fingerprint;placement.material_index=0;}
            const auto count=avatar.materials?avatar.materials->size():0;
            if(placement.material_index>=count)placement.material_index=0;
            const auto material_label=[&](std::size_t n){return std::to_string(n+1)+". "+((*avatar.materials)[n].empty()?"Unnamed material":(*avatar.materials)[n]);};
            ImGui::TextUnformatted("Individual material");ImGui::BeginDisabled(!count);ImGui::SetNextItemWidth(inner);
            const auto label=count?material_label(placement.material_index):"No materials";
            const bool materials=ImGui::BeginCombo("##avatar-material",label.c_str());if(layout)layout->material=last_rect();
            if(materials){ImGuiListClipper clipper;clipper.Begin(int(count));while(clipper.Step())for(int n=clipper.DisplayStart;n<clipper.DisplayEnd;++n){ImGui::PushID(n);
                    if(ImGui::Selectable(material_label(n).c_str(),placement.material_index==std::uint32_t(n)))placement.material_index=std::uint32_t(n);
                    if(layout&&n==1)layout->second_material=last_rect();
                    ImGui::PopID();}
                ImGui::EndCombo();}
            std::optional<AvatarShaderPreset> selected;
            if(avatar.profile&&count)for(const auto& override:avatar.profile->overrides)if(override.index==placement.material_index&&override.name==(*avatar.materials)[override.index])selected=override.preset;
            ImGui::SetNextItemWidth(inner);const bool overrides=ImGui::BeginCombo("##material-preset",!selected?"Use model preset":preset_label(*selected));
            if(layout)layout->material_override=last_rect();
            if(overrides){const auto choose=[&](const char* title,std::optional<AvatarShaderPreset> preset,ModMenuRect* rect){
                    if(ImGui::Selectable(title,selected==preset)){emit(AvatarActionKind::SetMaterialPreset);if(action){action->material=placement.material_index;action->preset=preset;}}if(rect)*rect=last_rect();};
                choose("Use model preset",{},layout?&layout->inherit:nullptr);
                choose("MToon",AvatarShaderPreset::MToon,layout?&layout->override_mtoon:nullptr);
                choose("MToon + Outline",AvatarShaderPreset::MToonOutline,layout?&layout->override_mtoon_outline:nullptr);
                choose("Extended Fast Gloss",AvatarShaderPreset::Enhanced,layout?&layout->override_enhanced:nullptr);
                choose("Extended Fast Matte",AvatarShaderPreset::Matte,layout?&layout->override_matte:nullptr);
                choose("Minimal",AvatarShaderPreset::Fast,layout?&layout->override_fast:nullptr);
                choose("Auto",AvatarShaderPreset::GameLighting,layout?&layout->override_game:nullptr);ImGui::EndCombo();}
            if(count&&avatar_preset_has_outline(selected.value_or(whole))){
                const auto color=avatar_material_outline_color(avatar.appearance.get(),placement.material_index);
                ImGui::TextUnformatted("Outline colour");ImGui::SetNextItemWidth(inner);
                const bool colors=ImGui::BeginCombo("##outline-color",color==AvatarOutlineColor::Model?"Model colour":"Black");
                if(layout)layout->outline_color=last_rect();
                if(colors){const auto choose=[&](const char* title,AvatarOutlineColor value,ModMenuRect* rect){
                        if(ImGui::Selectable(title,color==value)){emit(AvatarActionKind::SetOutlineColor);if(action){action->material=placement.material_index;action->outline_color=value;}}if(rect)*rect=last_rect();};
                    choose("Black",AvatarOutlineColor::Black,layout?&layout->outline_black:nullptr);
                    choose("Model colour",AvatarOutlineColor::Model,layout?&layout->outline_model:nullptr);ImGui::EndCombo();}
            }
            ImGui::EndDisabled();
            if(ImGui::Button("Reset material overrides",{inner,0}))emit(AvatarActionKind::ResetMaterials);
            if(layout)layout->reset_materials=last_rect();
            const auto effective=selected.value_or(whole);
            if(avatar_preset_is_toon(effective)){
                const auto material=avatar.mtoon_materials&&placement.material_index<avatar.mtoon_materials->size()?(*avatar.mtoon_materials)[placement.material_index]:MToonMenuMaterial{};
                ImGui::SetWindowFontScale(.75f);
                if(material.support==MToonMaterialSupport::None)ImGui::TextWrapped("This material has no MToon data. Existing rendering is used.");
                else if(material.support==MToonMaterialSupport::Transparent)ImGui::TextWrapped("Transparent MToon is not available yet. Existing rendering is used.");
                else{
                    switch(status.mtoon.state){
                    case MToonMenuState::NotRequested:case MToonMenuState::Preparing:ImGui::TextWrapped("Preparing MToon...");break;
                    case MToonMenuState::RendererUnavailable:ImGui::TextWrapped("MToon is unavailable on this renderer. Existing rendering is used.");break;
                    case MToonMenuState::WorldReady:ImGui::TextWrapped(status.mtoon.material(placement.material_index)?"MToon is ready for this view.":"Existing rendering is used for this material in this view.");break;
                    default:ImGui::TextWrapped("MToon is waiting for supported lighting in this view.");break;}
                    if(material.support==MToonMaterialSupport::TransparentForward)ImGui::TextWrapped("Transparent MToon keeps soft edges using the game's blended rendering. Custom draw order may differ; unsupported lighting keeps existing rendering.");
                    if(avatar_preset_has_outline(effective)){
                        if(material.support==MToonMaterialSupport::TransparentForward)ImGui::TextWrapped("Transparent outlines are unavailable.");
                        else if(!material.outline)ImGui::TextWrapped("No outline is authored for this material.");
                        else if(status.mtoon.state==MToonMenuState::WorldReady&&!status.mtoon.outline(placement.material_index))ImGui::TextWrapped("The authored outline is unavailable for this view.");}
                    ImGui::TextWrapped("When only environment lighting is available, or water effects are active, the game's lighting is retained.");
                }
                ImGui::SetWindowFontScale(1);
            }
            ImGui::SetWindowFontScale(.75f);ImGui::TextWrapped("New imports use MToon, with the colour-balance correction. MToon + Outline adds stronger authored edges, black by default; individual materials can use Model colour. Extended Fast Gloss and Matte retain supported material details with game lighting; Matte reduces shine. Minimal reduces material effects. Auto remains available for existing profiles. Saved model choices and individual overrides are preserved.");ImGui::SetWindowFontScale(1);ImGui::EndDisabled();
        }
        ImGui::EndDisabled();
    }
    ImGui::Dummy({0,1});ImGui::SetWindowFontScale(.75f);
    if(status.save_failed)ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),"Settings could not be saved.");
    else ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),status.startup_ready?"Ready · Escape to close":"Escape to close");
    if(status.startup_version&&ImGui::IsItemHovered())ImGui::SetTooltip("EnshroudedVRM %s",status.startup_version);
    if(layout)layout->scroll_max_y=ImGui::GetScrollMaxY();
    ImGui::SetWindowFontScale(1);ImGui::End();if(close)placement.dragging=false;return changed;
}
}
