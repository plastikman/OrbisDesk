// SPDX-License-Identifier: GPL-3.0-or-later
// Explicit staging roots. Never remove source data or overwrite an existing install.
struct ImportFile { std::string relative; std::uint64_t size; };
struct ImportFolder { std::string name, root; std::vector<ImportFile> files; std::vector<std::string> dirs, programs; };
bool ScanImport(ImportFolder& game, const std::string& rel, unsigned depth) {
  if (depth > 32 || game.files.size() + game.dirs.size() > 100000) return false;
  const auto path = game.root + (rel.empty() ? "" : "/" + rel);
  // ListFolder filters extensions; enumerate directly to include every game asset.
  DIR* dir = opendir(path.c_str()); if (!dir) return false;
  bool ok = true;
  for (;;) {
    errno = 0; auto e = readdir(dir); if (!e) { if (errno) ok = false; break; }
    const std::string name = e->d_name; if (name == "." || name == "..") continue;
    const auto child = rel.empty() ? name : rel + "/" + name;
    struct stat st{};
    if (lstat((game.root + "/" + child).c_str(), &st)) { ok = false; break; }
    if (S_ISDIR(st.st_mode)) { game.dirs.push_back(child); if (!ScanImport(game, child, depth + 1)) { ok = false; break; } }
    else if (S_ISREG(st.st_mode) && st.st_size >= 0) {
      game.files.push_back({child, static_cast<std::uint64_t>(st.st_size)});
      const auto lower = orbisdesk::LowerAscii(name);
      if (lower.size() > 4 && lower.substr(lower.size()-4) == ".exe" && !orbisdesk::ExcludedProgram(name) &&
          orbisdesk::ReadExeInfo(game.root + "/" + child).pe) game.programs.push_back(child);
    } else { ok = false; break; }
    if (game.files.size() + game.dirs.size() > 100000) { ok = false; break; }
  }
  closedir(dir); return ok;
}
bool CopyImport(const ImportFolder& game, const std::string& dest) {
  if (mkdir(dest.c_str(), 0777)) return false;
  for (const auto& d : game.dirs) if (mkdir((dest + "/" + d).c_str(), 0777)) return false;
  std::vector<char> buffer(262144);
  for (const auto& file : game.files) {
    int in = open((game.root + "/" + file.relative).c_str(), O_RDONLY | O_NOFOLLOW);
    if (in < 0) return false;
    struct stat before{};
    bool ok = !fstat(in, &before) && S_ISREG(before.st_mode) && static_cast<std::uint64_t>(before.st_size) == file.size;
    int out = ok ? open((dest + "/" + file.relative).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644) : -1;
    ok = ok && out >= 0; std::uint64_t bytes = 0;
    while (ok) {
      ssize_t n = read(in, buffer.data(), buffer.size()); if (n < 0 && errno == EINTR) continue;
      if (n < 0) { ok = false; break; } if (!n) break;
      ssize_t at = 0; while (at < n) { auto k = write(out, buffer.data()+at, n-at); if (k < 0 && errno == EINTR) continue; if (k <= 0) { ok=false; break; } at += k; }
      bytes += n;
    }
    struct stat after{};
    ok = ok && bytes == file.size && !fstat(in, &after) && before.st_size == after.st_size && before.st_mtime == after.st_mtime;
    close(in); if (out >= 0) { if (fsync(out)) ok=false; if (close(out)) ok=false; }
    if (!ok) return false;
  }
  return true;
}
void ImportGames(Shell& shell) {
  std::vector<ImportFolder> games;
  for (const auto& root : {orbisdesk::Roots().z + "/orbisdesk/import", std::string("/mnt/usb0/orbisdesk/import")}) {
    std::vector<orbisdesk::FolderEntry> entries;
    if (!orbisdesk::ListFolder(root, {}, &entries)) continue;
    for (const auto& e : entries) if (e.folder) games.push_back({e.name, root + "/" + e.name, {}, {}, {}});
  }
  int selected=0;
  for (;;) {
    bp::FoundView view; view.subtitle="IMPORT GAME FOLDERS FROM INTERNAL STORAGE OR USB"; view.selected=selected;
    view.empty="PLACE GAME FOLDERS IN /data/orbisdesk/import OR /mnt/usb0/orbisdesk/import";
    view.note="Choose a game and executable, then install to console or launch from its current folder. USB games require the drive to stay connected.";
    for (const auto& g : games) view.rows.push_back({g.name,g.root,"",false,false});
    view.hints={{bp::kNoButton,bp::kUpDown,"CHOOSE"},{bp::kCross,"","IMPORT"},{bp::kCircle,"","BACK"}};
    Present([&](bp::Painter& p){bp::DrawFound(p,view);});
    unsigned b=steam_ui_wait(STEAM_UI_UP|STEAM_UI_DOWN|STEAM_UI_CROSS|STEAM_UI_CIRCLE);
    if(b==STEAM_UI_CIRCLE)return;
    if(b==STEAM_UI_UP&&selected>0)--selected;
    if(b==STEAM_UI_DOWN&&selected+1<static_cast<int>(games.size()))++selected;
    if(b!=STEAM_UI_CROSS||games.empty())continue;
    auto game=games[selected]; Splash("SCANNING GAME FILES");
    if(!ScanImport(game,"",0)||game.programs.empty()){StorageMessage("IMPORT\nCOULD NOT SCAN THE FOLDER OR FIND A GAME EXECUTABLE.");continue;}
    int exe=0;
    for (;;) {
      bp::FoundView choice; choice.subtitle="CHOOSE THE GAME EXECUTABLE"; choice.selected=exe;
      for(const auto& program:game.programs)choice.rows.push_back({program,"","",false,false});
      choice.hints={{bp::kNoButton,bp::kUpDown,"CHOOSE"},{bp::kCross,"","CONTINUE"},{bp::kCircle,"","CANCEL"}};
      Present([&](bp::Painter& p){bp::DrawFound(p,choice);});
      b=steam_ui_wait(STEAM_UI_UP|STEAM_UI_DOWN|STEAM_UI_CROSS|STEAM_UI_CIRCLE);
      if(b==STEAM_UI_UP&&exe>0)--exe;
      if(b==STEAM_UI_DOWN&&exe+1<static_cast<int>(game.programs.size()))++exe;
      if(b==STEAM_UI_CIRCLE)break;
      if(b!=STEAM_UI_CROSS)continue;
      int mode=0; bool canceled=false;
      for (;;) {
        bp::FoundView action; action.subtitle="HOW DO YOU WANT TO PLAY?"; action.selected=mode;
        action.rows.push_back({"INSTALL TO CONSOLE","Copy the game into internal managed storage.","",false,false});
        action.rows.push_back({"LAUNCH FROM HERE","Use the current folder without copying files.","",false,false});
        action.note="Installing keeps the source folder. Launching from USB requires the drive to remain connected. Both options add the game to the library.";
        action.hints={{bp::kNoButton,bp::kUpDown,"CHOOSE"},{bp::kCross,"","CONFIRM"},{bp::kCircle,"","BACK"}};
        Present([&](bp::Painter& p){bp::DrawFound(p,action);});
        b=steam_ui_wait(STEAM_UI_UP|STEAM_UI_DOWN|STEAM_UI_CROSS|STEAM_UI_CIRCLE);
        if(b==STEAM_UI_UP)mode=0;
        if(b==STEAM_UI_DOWN)mode=1;
        if(b==STEAM_UI_CIRCLE){canceled=true;break;}
        if(b==STEAM_UI_CROSS)break;
      }
      if(canceled)continue;
      std::string destination=game.root;
      if(mode==0){
        const auto base=orbisdesk::Roots().z+"/orbisdesk/local-games";
        if(mkdir(base.c_str(),0777)&&errno!=EEXIST){StorageMessage("IMPORT\nCOULD NOT CREATE GAME STORAGE.");break;}
        destination=base+"/"+std::to_string(orbisdesk::NonSteamId(orbisdesk::UnixToWindows(game.root)));
        Splash("COPYING GAME FILES - PLEASE WAIT");
        if(!CopyImport(game,destination)){StorageMessage("IMPORT\nCOPY FAILED OR DESTINATION ALREADY EXISTS. SOURCE KEPT. CHECK FREE SPACE AND REMOVE THE INCOMPLETE DESTINATION BEFORE RETRYING.\n"+destination);break;}
      }
      orbisdesk::Candidate candidate; candidate.name=game.name; candidate.program=orbisdesk::UnixToWindows(destination+"/"+game.programs[exe]); candidate.folder=orbisdesk::WindowsFolder(candidate.program);
      if(AddGames(shell,{NewGame(candidate)},std::vector<CoverPick>(1),std::vector<bool>(1,false)))return;
      break;
    }
  }
}
