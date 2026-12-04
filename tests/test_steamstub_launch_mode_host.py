#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Actual ColdClient state/menu/plan code with simulated pad and temporary game files."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
text = (root/'native/steam/steam_bigpicture.inc.cpp').read_text()
def part(start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)]

code = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdarg>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <vector>
#include <unistd.h>
#include "steam_ui.h"
#include "steam_bp.h"
#include "pw_steamstub_profile.h"
namespace fs=std::filesystem;
static std::string game_root;
static std::string failure;
static std::deque<unsigned> pad;
static unsigned refreshed;
static std::string registry_seed_state;
struct Game {uint32_t app=0;std::string name;bool non_steam=false;
 struct NonSteam {uint32_t id=0;std::string program,folder,options;} ns;};
static std::string GameRoot(uint32_t) {return game_root;}
static void note(const char*,...) {}
static void trace_note(const char*,...) {}
static bool ReadAll(const std::string& p,std::string* out,int* error) {
    std::ifstream f(p);if(!f){*error=ENOENT;return false;}
    *out=std::string(std::istreambuf_iterator<char>(f),{});return true;
}
static bool WriteText(const std::string& p,const std::string& s,int) {
    if(!failure.empty()&&p.find(failure)!=std::string::npos){failure.clear();return false;}
    std::ofstream f(p);f<<s;return bool(f);
}
namespace orbisdesk {
struct Check {bool present=true,pe=true,steamstub=true;std::string arch="x86";};
struct InstalledRecord {bool steamstub=true,steam_api=true;int format=2;std::vector<std::string> steam_api_paths={"steam_api.dll"};
 std::vector<Check> checks={{}};std::vector<int> launches;std::string language="english",arch="x86";};
struct LaunchEntry {bool ok=true;size_t index=0;std::string image,directory,arguments,skipped;bool chosen=false,chosen_missing=false;};
struct InstallResult {bool ok;std::vector<int> launches;std::vector<Check> checks;};
struct Shortcuts {bool launcher;};
static bool emulated;
static bool restore_fail;
static unsigned forgotten_emulators;
static bool PathExists(const std::string& p){return fs::exists(p);}
static std::string WindowsToUnix(const std::string& p){return p;}
static bool EmulatorEnabled(const std::string&){return emulated;}
struct LaunchOverride {bool set=false;};  // no executable chosen on the game's page (steam_shortcut.h)
static LaunchOverride ReadLaunchOverride(const std::string&){return {};}
static std::string RegistrySeedPath(const std::string& p){return p+"/registry.seed";}
static std::string RegistrySeedStatePath(const std::string& p){return p+"/registry.seed.state";}
static std::string RegistrySeedState(const std::string&){return registry_seed_state;}
static bool SetRegistrySeedState(const std::string&,const std::string& state){registry_seed_state=state;return true;}
static std::string UnixToWindows(const std::string& p){return p;}
static std::string WindowsFolder(const std::string& p){auto i=p.find_last_of("/\\");return i==std::string::npos?std::string():p.substr(0,i);}
static bool RestoreEmulator(const std::string&,void(*)(const char*,...),std::string*){if(restore_fail)return false;emulated=false;return true;}
static bool ForgetEmulator(const std::string&){++forgotten_emulators;emulated=false;return true;}
static bool EnableEmulator(const std::string&,uint32_t,const std::vector<std::string>&,const std::string&,
                           void(*)(const char*,...),std::string*){emulated=true;return true;}
static LaunchEntry ChooseLaunchEntry(const std::vector<int>&,const std::vector<Check>&,const std::string& p,
                                    const std::string&,bool){LaunchEntry e;e.image=p+"/game.exe";e.directory=p;return e;}
static Shortcuts WriteGameShortcuts(uint32_t,const std::string&,const InstallResult&,const std::string&,
                                    const std::string&,const std::string&,bool cold){return {cold};}
}
constexpr const char* kColdClientFile=".orbisdesk-coldclient.txt";
constexpr const char* kLaunchModeFile=".orbisdesk-launch-mode.txt";
static std::string kLaunchPlanDir;
static std::string cold_dir;
#define kColdClientDir cold_dir
constexpr const char* kColdClientWindows="C:\\orbis\\steam\\coldclient";
static void StorageMessage(const std::string&){}
static std::string SecondLauncher(const std::string&){return "";}
static bool Confirm(const std::string&,const std::string&,const std::string&,const std::string&,
                    const std::string&,bool,int){return true;}
static void ToggleEmulator(const Game&,const std::string&,const orbisdesk::InstalledRecord&){orbisdesk::emulated=true;}
template<class F>static void Present(F){} // rendering has its own gallery; exercise the actual menu's state transitions
extern "C" unsigned steam_ui_wait(unsigned mask){assert(!pad.empty());unsigned b=pad.front();pad.pop_front();assert(mask&b);return b;}
extern "C" int steam_ui_show(const char*,const char*){return 0;}
static void RefreshLaunchPlan(uint32_t){++refreshed;}
''' + part('struct ColdClientState {','// a second launcher') + part('bool ColdClientFilesReady(',"// The loader's ini")
code += part("// The loader's ini",'// ---- each installed game')
code += part('struct LaunchPlan {','void RefreshLaunchPlan(')
code += part('enum class NonSteamSeedRoute {','void PlayGame(')
code += part('enum LaunchMode {','bool LaunchModeMenu(const Game& game, const bp::GameView& page, const orbisdesk::InstalledRecord& record);')
code += part('std::string LaunchModeText(', '// Triangle on an installed')
code += part('bool LaunchModeMenu(const Game& game, const bp::GameView& page, const orbisdesk::InstalledRecord& record) {',
             'std::string ArchName(')
code += r'''
int main(int argc,char** argv){
 assert(argc==2);game_root=std::string(argv[1])+"/one";cold_dir=std::string(argv[1])+"/cold";
 kLaunchPlanDir=std::string(argv[1])+"/launch";
 fs::create_directories(game_root);fs::create_directories(cold_dir);
 for(auto n:{"steamclient.dll","steamclient64.dll","steamclient_loader_x86.exe","steamclient_loader_x64.exe",
              "orbisdesk_steamstub_x86.dll","orbisdesk_steamstub_x64.dll"})std::ofstream(cold_dir+"/"+n)<<"fixture";
 std::ofstream(game_root+"/game.exe")<<"EXE unchanged";
 Game game;game.app=19680;game.name="fixture";orbisdesk::InstalledRecord record;bp::GameView page;
 assert(CurrentLaunchMode(game_root)==kModeDirect);
 assert(RecommendedLaunchMode(record)==kModeOnline);
 assert(WriteText(game_root+"/"+kColdClientFile,"on\n",0644));
 assert(CurrentLaunchMode(game_root)==kModeCold&&!ReadColdClient(game_root).compatibility);
 pad={STEAM_UI_DOWN,STEAM_UI_CROSS};assert(LaunchModeMenu(game,page,record));
 assert(CurrentLaunchMode(game_root)==kModeCompat&&ReadColdClient(game_root).compatibility);
 auto marker=game_root+"/game.exe"+PW_STEAMSTUB_SUFFIX;
 std::string contents;int error=0;assert(ReadAll(marker,&contents,&error)&&contents==PW_STEAMSTUB_MAGIC);
 auto plan=PlanLaunch(game.app,record,game_root);assert(plan.ok&&plan.start.image.find("loader_x86.exe")!=std::string::npos);
 fs::remove(marker);orbisdesk::LaunchEntry loader,entry;entry.image=game_root+"/game.exe";
 assert(SetUpColdClient(game,record,entry,&loader)&&fs::exists(marker)); // Play restores the same per-EXE marker
 pad={STEAM_UI_UP,STEAM_UI_CROSS};assert(LaunchModeMenu(game,page,record));
 assert(CurrentLaunchMode(game_root)==kModeCold&&!fs::exists(marker));
 failure=kColdClientFile;unsigned before=refreshed;
 pad={STEAM_UI_DOWN,STEAM_UI_CROSS};assert(!LaunchModeMenu(game,page,record));
 assert(CurrentLaunchMode(game_root)==kModeCold&&!fs::exists(marker)&&refreshed==before);
 failure=PW_STEAMSTUB_SUFFIX;pad={STEAM_UI_DOWN,STEAM_UI_CROSS};assert(!LaunchModeMenu(game,page,record));
 assert(CurrentLaunchMode(game_root)==kModeCold&&refreshed==before);
 pad={STEAM_UI_DOWN,STEAM_UI_CROSS};assert(LaunchModeMenu(game,page,record));
 pad={STEAM_UI_DOWN,STEAM_UI_CROSS};assert(LaunchModeMenu(game,page,record));
 pad={STEAM_UI_DOWN,STEAM_UI_CROSS};assert(LaunchModeMenu(game,page,record));
 assert(CurrentLaunchMode(game_root)==kModeDirect&&!fs::exists(marker));
 pad={STEAM_UI_UP,STEAM_UI_CROSS};assert(LaunchModeMenu(game,page,record));
 assert(CurrentLaunchMode(game_root)==kModeOnline);
 assert(LaunchModeUnavailable(kModeOnline,game_root,record).empty());
 assert(ShortcutThroughLauncher(game_root));  // its shortcuts and tile: steam-open --play, which asks Big Picture
 auto online_plan=PlanLaunch(game.app,record,game_root);
 assert(online_plan.ok&&online_plan.online&&online_plan.start.image==game_root+"/game.exe"&&online_plan.ini.empty());
 pad={STEAM_UI_DOWN,STEAM_UI_CROSS};assert(LaunchModeMenu(game,page,record));
 assert(CurrentLaunchMode(game_root)==kModeDirect&&!ShortcutThroughLauncher(game_root));
 std::ofstream(game_root+"/registry.seed")<<"[HKCU\\Software\\Example]\\n\"Key\"=string:\"value\"\\n";
 record.steamstub=false;for(auto& check:record.checks)check.steamstub=false;
 registry_seed_state="pending";
 auto seeded_plan=PlanLaunch(game.app,record,game_root);
 assert(seeded_plan.ok&&seeded_plan.registry_seed==game_root+"/registry.seed");
 assert(seeded_plan.registry_state==game_root+"/registry.seed.state");
 assert(ShortcutThroughLauncher(game_root));
 registry_seed_state="applied";assert(!ShortcutThroughLauncher(game_root));
 registry_seed_state="failed";assert(ShortcutThroughLauncher(game_root));
 fs::remove(game_root+"/registry.seed");assert(!ShortcutThroughLauncher(game_root));
 registry_seed_state.clear();
 Game imported;imported.app=0x80000001u;imported.name="imported";imported.non_steam=true;
 imported.ns.id=imported.app;imported.ns.program=game_root+"/game.exe";imported.ns.folder=game_root;imported.ns.options="-windowed";
 std::ofstream(game_root+"/registry.seed")<<"[HKCU\\Software\\Example]\n\"Key\"=string:\"value\"\n";
 orbisdesk::LaunchEntry imported_launch;registry_seed_state.clear();
 assert(PrepareNonSteamRegistrySeed(imported,&imported_launch)==NonSteamSeedRoute::kReady);
 assert(imported_launch.image=="C:\\orbis\\steam-open.exe"&&imported_launch.arguments=="--play "+std::to_string(imported.app));
 std::string imported_plan;assert(ReadAll(kLaunchPlanDir+"/"+std::to_string(imported.app)+".plan",&imported_plan,&error));
 assert(imported_plan.find("registry_seed="+game_root+"/registry.seed\n")!=std::string::npos);
 assert(imported_plan.find("command=\""+game_root+"/game.exe\" -windowed\n")!=std::string::npos);
 assert(registry_seed_state=="pending");registry_seed_state="applied";
 assert(PrepareNonSteamRegistrySeed(imported,&imported_launch)==NonSteamSeedRoute::kNone);
 fs::remove(game_root+"/registry.seed");registry_seed_state.clear();
 record.steamstub=true;for(auto& check:record.checks)check.steamstub=true;
 orbisdesk::emulated=true;orbisdesk::restore_fail=true;
 pad={STEAM_UI_DOWN,STEAM_UI_DOWN,STEAM_UI_DOWN,STEAM_UI_CROSS};
 assert(!LaunchModeMenu(game,page,record));
 assert(orbisdesk::emulated&&orbisdesk::forgotten_emulators==0);
 orbisdesk::restore_fail=false;orbisdesk::emulated=false;
 record.steamstub=false;for(auto& check:record.checks)check.steamstub=false;
 assert(!LaunchModeUnavailable(kModeCompat,game_root,record).empty());
 record.steamstub=true;fs::remove(cold_dir+"/orbisdesk_steamstub_x86.dll");
 assert(!LaunchModeUnavailable(kModeCompat,game_root,record).empty());
 assert(ColdClientFilesReady()&&!ColdClientFilesReady(true));
 assert(ReadAll(game_root+"/game.exe",&contents,&error)&&contents=="EXE unchanged");
 assert(!fs::exists(std::string(argv[1])+"/two/game.exe"+PW_STEAMSTUB_SUFFIX));
 puts("PASS actual launch modes: old ColdClient unchanged, Online Steam mode and its online launch plan, protected DLL restore failure, opt-in, Play and plan, disable, failures/rollback, missing payload, EXE unchanged");
}
'''
with tempfile.TemporaryDirectory(prefix='orbisdesk-compat-menu-') as temporary:
    path=Path(temporary)
    (path/'check.cpp').write_text(code)
    subprocess.run(['clang++-19','-fuse-ld=lld','-std=c++17','-O1','-g','-Wall','-Wextra','-Werror',
                    '-Wno-unused-function','-fsanitize=address,undefined','-no-pie',
                    '-I'+str(root/'native/steam'),'-I'+str(root/'platform/ps4'),
                    str(path/'check.cpp'),'-o',str(path/'check')],check=True)
    subprocess.run([str(path/'check'),str(path)],check=True,timeout=20)
