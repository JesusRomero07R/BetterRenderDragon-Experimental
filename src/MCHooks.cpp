#include <windows.h>
#include <MinHook.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <atomic>
#include <mutex>
#include <nlohmann/json.hpp>
#include "gui/Options.h"
#include "Global.h"
#include "api/Logger.h"
#include "mc/client/dragon/framerenderer/DeferredShadingParameters.h"
dragon::framerenderer::DeferredShadingParameters *gDeferredParams = nullptr;
namespace fs=std::filesystem;
using json=nlohmann::json;
namespace {
fs::path root,vanilla;
using Table=std::map<std::wstring,fs::path>;
std::atomic<std::shared_ptr<const Table>> current;
bool follow=false;
fs::path users;
json globals=json::array();

std::atomic<unsigned> hits{0};
decltype(&CreateFileW) openW=nullptr;
json readJson(const fs::path &p){
 std::ifstream f(p); if(!f) return nullptr;
 return json::parse(f,nullptr,false,true);
}
bool simple(std::string s){return !s.empty() && s!="." && s!=".." && s.find_first_of("/\\:")==std::string::npos;}
std::string textField(const json& obj, const char* key, const char* fallback=""){
 auto it=obj.find(key);
 return it!=obj.end() && it->is_string()?it->get<std::string>():fallback;
}
fs::path selectionPath(){
 wchar_t file[32768]{};
 DWORD n=GetModuleFileNameW(Global::hModule,file,32768);
 if(Global::hModule && n && n<32768)
  return fs::path(file).parent_path()/L"selection.json";
 return root/L"mods/BetterRenderDragon/selection.json";
}
std::atomic<std::shared_ptr<const std::string>> displayName;
void selectPacks(json list){
 std::string names;
 Table materials;
 auto packs=users/L"Shared/games/com.mojang/resource_packs";
 if(!list.is_array())list=json::array();
 if(follow)for(auto &g:globals)list.push_back(g);
 for(auto &item:list){
  if(!item.is_object())continue;
  auto uuid=textField(item,"pack_id"); auto sub=textField(item,"subpack","default");
  if(uuid.empty())continue;
  std::error_code dirError;
  for(auto &dir:fs::directory_iterator(packs,dirError)){
   if(!dir.is_directory(dirError) || dir.is_symlink(dirError))continue;
   auto m=readJson(dir.path()/L"manifest.json");
   if(!m.is_object() || !m.contains("header") || !m["header"].is_object() || textField(m["header"],"uuid")!=uuid)continue;
   auto add=[&](fs::path folder){
    if(!fs::is_directory(folder))return;
    for(auto &e:fs::directory_iterator(folder)){
     auto name=e.path().filename().wstring();
     if(!name.ends_with(L".material.bin")||!e.is_regular_file()||e.is_symlink()||!fs::is_regular_file(vanilla/name))continue;
     if(!e.file_size()||e.file_size()>67108864)continue;
     materials.try_emplace(name,e.path());
    }
   };
   auto before=materials.size(); if(simple(sub))add(dir.path()/L"subpacks"/fs::u8path(sub)/L"renderer/materials");
   add(dir.path()/L"renderer/materials");
   if(materials.size()>before && uuid=="9356440a-acc1-49d9-99f9-516ff2df4453"){
    for(auto rel:{L"atmospheric_weather.json",L"average_luminance.json",L"tone_mapping.json",
                  L"platform_config/pc/reflection_configuration.pc.json"}){
     auto src=dir.path()/L"renderer"/rel;
     auto dst=(vanilla.parent_path()/rel).lexically_normal();
     if(fs::is_regular_file(dst)&&fs::is_regular_file(src)&&!fs::is_symlink(src)
        &&fs::file_size(src)<1048576 && readJson(src).is_object()){
      materials.try_emplace(dst.wstring(),src);
      Logger::log("Mirai config ready: %s",src.filename().string().c_str());
     }
    }
   }
   if(materials.size()>before){
    auto name=textField(m["header"],"name","Unnamed pack");
    for(size_t pos=0;(pos=name.find("\xC2\xA7",pos))!=std::string::npos;)name.erase(pos,3);
    if(!names.empty())names+=" + ";
    names+=name;
   }
   Logger::log("Pack %s (%s) %s",uuid.c_str(),sub.c_str(),textField(m["header"],"name").c_str());
   break;
  }
 }

 Logger::log("Pack files: %u",(unsigned)materials.size());
 displayName.store(std::make_shared<const std::string>(names.empty()?"Vanilla":names)); current.store(std::make_shared<const Table>(std::move(materials)));
}
void scan(){
 wchar_t exe[32768]={}; GetModuleFileNameW(nullptr,exe,32768);
 root=fs::path(exe).parent_path();
 vanilla=(root/L"data/renderer/materials").lexically_normal();
 users=root/L"Minecraft Bedrock/Users";
 auto packs=users/L"Shared/games/com.mojang/resource_packs";
 auto choice=readJson(selectionPath());
 std::string mode=textField(choice,"mode","auto");
 if(mode=="off")return;
 follow=mode=="auto";
 json list=json::array();
 if(mode=="pack")list.push_back(choice);
 else {
  fs::file_time_type newest=fs::file_time_type::min();
  auto consider=[&](fs::path path,fs::path stamp){
   if(!fs::exists(stamp))return;
   auto t=fs::last_write_time(stamp);
   if(t>newest){newest=t;list=readJson(path);}
  };
  for(auto &u:fs::directory_iterator(users)){
   auto mc=u.path()/L"games/com.mojang";
   auto worlds=mc/L"minecraftWorlds";
   if(mode=="auto" && fs::is_directory(worlds))for(auto &w:fs::directory_iterator(worlds)){
    consider(w.path()/L"world_resource_packs.json",w.path()/L"level.dat");
    consider(w.path()/L"world_resource_packs.json",w.path()/L"world_resource_packs.json");
   }
   for(auto path:{mc/L"minecraftpe/global_resource_packs.json",mc/L"global_resource_packs.json",u.path()/L"global_resource_packs.json"})
    if(fs::is_regular_file(path)){auto g=readJson(path);if(g.is_array())globals=g;consider(path,path);}
  }
 }

 if(follow && list==globals)list=json::array();
 selectPacks(list);
}
std::mutex selectionLock;
fs::path selectedWorld;
fs::file_time_type selectedTime=fs::file_time_type::min();
void updateWorld(const fs::path &hint={}){
 std::lock_guard<std::mutex> lock(selectionLock);
 fs::file_time_type latest=fs::file_time_type::min();
 fs::path chosen;
 std::error_code ec;
 for(auto &user:fs::directory_iterator(users,ec)){
  auto worlds=user.path()/L"games/com.mojang/minecraftWorlds";
  for(auto &w:fs::directory_iterator(worlds,ec)){
   auto stamp=fs::last_write_time(w.path()/L"level.dat",ec);
   if(!ec && stamp>latest){latest=stamp;chosen=w.path();}
  }
 }
 bool matched=false;
 if(!hint.empty() && hint.parent_path().filename()==L"minecraftWorlds"){
  for(auto &u:fs::directory_iterator(users,ec)){
   auto dir=u.path()/L"games/com.mojang/minecraftWorlds"/hint.filename();
   auto t=fs::last_write_time(dir/L"level.dat",ec);
   if(!ec && dir.filename()!=L".." && dir.filename()!=L"." && fs::equivalent(dir,hint,ec)){
     matched=true;
    chosen=dir;
    latest=t;
    break;
   }
  }
 }
 if(chosen.empty() || (!hint.empty() && !matched))return;
 auto file=chosen/L"world_resource_packs.json";
 auto updated=fs::last_write_time(file,ec);
 if(!ec && updated>latest)latest=updated;
 static ULONGLONG pinnedUntil=0;
 if(matched)pinnedUntil=GetTickCount64()+5000;
 if(hint.empty() && GetTickCount64()<pinnedUntil && !selectedWorld.empty())return;
 if(chosen==selectedWorld && selectedTime==latest)return;
 auto list=readJson(file);
 if(list.is_discarded())return;
 Logger::log("level.dat world %s",chosen.filename().string().c_str());
 selectPacks(list);
 selectedWorld=chosen;
 selectedTime=latest;
 hits.store(0);
}
HANDLE WINAPI readMaterial(LPCWSTR path,DWORD access,DWORD share,LPSECURITY_ATTRIBUTES sec,DWORD disp,DWORD flags,HANDLE tmpl){
 static thread_local bool checking=false;
 if(!checking && follow && path){
  std::wstring_view v(path);
  if(v.ends_with(L"CURRENT") || v.ends_with(L"level.dat_new") || v.ends_with(L"world_resource_packs.json")){
   checking=true;
   try{
    fs::path f(path);
    auto w=f.parent_path();
    if(w.filename()==L"db")w=w.parent_path();
    if(w.parent_path().filename()==L"minecraftWorlds"){
     Logger::log("World event %s %s",w.filename().string().c_str(),f.filename().string().c_str());
     if(f.filename()!=L"world_resource_packs.json")updateWorld(w);
    }
   }catch(...){}
   checking=false;
  }
 }
 std::wstring_view request(path?path:L"");
 bool config=request.ends_with(L"atmospheric_weather.json")||request.ends_with(L"average_luminance.json")
             ||request.ends_with(L"tone_mapping.json")||request.ends_with(L"reflection_configuration.pc.json");
 if(!checking && path && disp==OPEN_EXISTING && !(access&(GENERIC_WRITE|DELETE|FILE_WRITE_DATA|FILE_APPEND_DATA)) && !(flags&FILE_FLAG_DELETE_ON_CLOSE) && (config||request.ends_with(L".material.bin"))){
  checking=true;
  try{
   auto p=fs::absolute(path).lexically_normal();
   if(follow && !_wcsicmp(p.parent_path().c_str(),vanilla.c_str()))updateWorld();
   auto table=current.load();
   auto it=table->find(config?p.wstring():p.filename().wstring());
   if(it!=table->end() && (config||!_wcsicmp(p.parent_path().c_str(),vanilla.c_str()))){
    auto h=openW(it->second.c_str(),access,share,sec,disp,flags,tmpl);
    if(h!=INVALID_HANDLE_VALUE){
     if(config)Logger::log("Mirai config opened: %s",p.filename().string().c_str());
     if(hits.fetch_add(1)<64)Logger::log("Loaded %s / %s",it->second.parent_path().parent_path().parent_path().filename().string().c_str(),it->second.filename().string().c_str());
     checking=false; return h;
    }
   }
  }catch(...){}
  checking=false;
 }
 return openW(path,access,share,sec,disp,flags,tmpl);
}
}
void initMCHooks(){
 brd::Options::reloadShadersAvailable=false;
 if(!brd::Options::materialBinLoaderEnabled||!brd::Options::redirectShaders)return;
 try{scan();}catch(...){Logger::log("Pack scan failed");return;}
 if(!current.load())return;
 auto status=MH_CreateHook(&CreateFileW,(void*)&readMaterial,(void**)&openW);
 if(status==MH_OK) status=MH_EnableHook(&CreateFileW);
 Logger::log("Material reader: %d",int(status));
}



std::string packStatus(){
 auto n=displayName.load();
 auto t=current.load();
 if(!n || !t)return "Disabled";
 return *n+" ("+std::to_string(t->size())+" files)";
}
