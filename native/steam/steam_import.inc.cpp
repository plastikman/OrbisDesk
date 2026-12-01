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
struct ImportCopyFailure { std::string step, path; int error = 0; };
void ImportCopyFail(ImportCopyFailure* failure, const char* step, const std::string& path, int error = errno) {
  if (!failure) return;
  failure->step = step;
  failure->path = path;
  failure->error = error ? error : EIO;
}

bool SamePrefix(const std::string& source, const std::string& target, std::uint64_t length,
                std::vector<char>* a, std::vector<char>* b, ImportCopyFailure* failure) {
  int in = open(source.c_str(), O_RDONLY | O_NOFOLLOW);
  if (in < 0) { ImportCopyFail(failure, "open source", source); return false; }
  int out = open(target.c_str(), O_RDONLY | O_NOFOLLOW);
  if (out < 0) { int error=errno; close(in); ImportCopyFail(failure, "open partial copy", target, error); return false; }
  std::uint64_t left=length;
  bool same=true;
  while (left) {
    const size_t want=static_cast<size_t>(std::min<std::uint64_t>(left,a->size()));
    ssize_t n;
    do { n=read(in,a->data(),want); } while(n<0&&errno==EINTR);
    if(n<=0) { ImportCopyFail(failure,"read source",source,n<0?errno:EIO); same=false; break; }
    size_t got=0;
    while(got<static_cast<size_t>(n)) {
      ssize_t r;
      do { r=read(out,b->data()+got,static_cast<size_t>(n)-got); } while(r<0&&errno==EINTR);
      if(r<=0) { ImportCopyFail(failure,"read partial copy",target,r<0?errno:EIO); same=false; break; }
      got+=static_cast<size_t>(r);
    }
    if(!same)break;
    if(std::memcmp(a->data(),b->data(),static_cast<size_t>(n))) {
      ImportCopyFail(failure,"verify partial copy",target,EILSEQ); same=false; break;
    }
    left-=static_cast<size_t>(n);
  }
  const int in_error=close(in),out_error=close(out);
  if(same&&in_error) { ImportCopyFail(failure,"close source",source); same=false; }
  if(same&&out_error) { ImportCopyFail(failure,"close partial copy",target); same=false; }
  return same;
}

bool CheckPartialTree(const ImportFolder& game, const std::string& dest, const std::string& rel,
                      const std::map<std::string,std::uint64_t>& files, const std::set<std::string>& dirs,
                      std::vector<char>* a, std::vector<char>* b, ImportCopyFailure* failure) {
  const std::string path=rel.empty()?dest:dest+"/"+rel;
  DIR* dir=opendir(path.c_str());
  if(!dir) { ImportCopyFail(failure,"open existing destination",rel.empty()?dest:rel); return false; }
  bool ok=true;
  for(;;) {
    errno=0; dirent* entry=readdir(dir);
    if(!entry) { if(errno) { ImportCopyFail(failure,"read existing destination",rel.empty()?dest:rel); ok=false; } break; }
    const std::string name=entry->d_name;
    if(name=="."||name=="..")continue;
    const std::string child=rel.empty()?name:rel+"/"+name;
    struct stat st{};
    if(lstat((dest+"/"+child).c_str(),&st)) { ImportCopyFail(failure,"inspect existing destination",child); ok=false; break; }
    if(S_ISDIR(st.st_mode)) {
      if(!dirs.count(child)) { ImportCopyFail(failure,"unexpected destination folder",child,EEXIST); ok=false; break; }
      if(!CheckPartialTree(game,dest,child,files,dirs,a,b,failure)) { ok=false; break; }
    } else if(S_ISREG(st.st_mode)) {
      auto known=files.find(child);
      if(known==files.end()||st.st_size<0||static_cast<std::uint64_t>(st.st_size)>known->second) {
        ImportCopyFail(failure,"unexpected destination file",child,EEXIST); ok=false; break;
      }
      const std::string source=game.root+"/"+child;
      if(!SamePrefix(source,dest+"/"+child,static_cast<std::uint64_t>(st.st_size),a,b,failure)) { ok=false; break; }
    } else { ImportCopyFail(failure,"unsupported destination entry",child,EEXIST); ok=false; break; }
  }
  closedir(dir);
  return ok;
}

bool ReadCopyState(const std::string& path, std::string* contents, bool* exists, ImportCopyFailure* failure) {
  *exists=false; contents->clear();
  int fd=open(path.c_str(),O_RDONLY|O_NOFOLLOW);
  if(fd<0) { if(errno==ENOENT)return true; ImportCopyFail(failure,"open copy state",path); return false; }
  *exists=true;
  char buffer[512];
  for(;;) {
    ssize_t n; do { n=read(fd,buffer,sizeof(buffer)); } while(n<0&&errno==EINTR);
    if(n<0) { ImportCopyFail(failure,"read copy state",path); close(fd); return false; }
    if(!n)break;
    if(contents->size()+static_cast<size_t>(n)>sizeof(buffer)) { ImportCopyFail(failure,"read copy state",path,EFBIG); close(fd); return false; }
    contents->append(buffer,static_cast<size_t>(n));
  }
  if(close(fd)) { ImportCopyFail(failure,"close copy state",path); return false; }
  return true;
}

bool WriteCopyState(const std::string& path, const std::string& contents, bool replace_partial,
                    ImportCopyFailure* failure) {
  int fd=open(path.c_str(),O_WRONLY|O_CREAT|(replace_partial?O_TRUNC:O_EXCL)|O_NOFOLLOW,0600);
  if(fd<0) { ImportCopyFail(failure,"create copy state",path); return false; }
  size_t done=0;
  while(done<contents.size()) {
    ssize_t n; do { n=write(fd,contents.data()+done,contents.size()-done); } while(n<0&&errno==EINTR);
    if(n<=0) { ImportCopyFail(failure,"write copy state",path,n<0?errno:EIO); close(fd); return false; }
    done+=static_cast<size_t>(n);
  }
  if(fsync(fd)) { ImportCopyFail(failure,"sync copy state",path); close(fd); return false; }
  if(close(fd)) { ImportCopyFail(failure,"close copy state",path); return false; }
  return true;
}

bool PrepareCopyDestination(const ImportFolder& game, const std::string& dest,
                            const std::map<std::string,std::uint64_t>& files,
                            const std::set<std::string>& dirs, std::vector<char>* a, std::vector<char>* b,
                            std::string* state_path, ImportCopyFailure* failure) {
  struct stat st{};
  if(lstat(dest.c_str(),&st)) {
    if(errno!=ENOENT) { ImportCopyFail(failure,"inspect destination",dest); return false; }
    if(mkdir(dest.c_str(),0777)) { ImportCopyFail(failure,"create destination",dest); return false; }
  } else if(!S_ISDIR(st.st_mode)) { ImportCopyFail(failure,"destination is not a folder",dest,EEXIST); return false; }

  *state_path=dest+".orbisdesk-import-state";
  const std::string expected="OrbisDesk import state v1\n"+game.root+"\n";
  std::string recorded; bool exists=false;
  if(!ReadCopyState(*state_path,&recorded,&exists,failure))return false;
  if(exists&&recorded==expected)return true;
  if(exists&&(recorded.size()>expected.size()||expected.compare(0,recorded.size(),recorded)!=0)) {
    ImportCopyFail(failure,"copy state belongs to another source",*state_path,EEXIST); return false;
  }
  // Older builds copied directly into the final folder and left no ownership marker.
  // Accept only an exact source-tree subset; this safely migrates interrupted copies.
  if(!CheckPartialTree(game,dest,"",files,dirs,a,b,failure))return false;
  return WriteCopyState(*state_path,expected,exists,failure);
}

bool CopyImport(const ImportFolder& game, const std::string& dest, ImportCopyFailure* failure) {
  std::map<std::string,std::uint64_t> files;
  std::set<std::string> dirs(game.dirs.begin(),game.dirs.end());
  for(const auto& file:game.files)files.emplace(file.relative,file.size);
  std::vector<char> buffer(262144), verify(262144);
  std::string state_path;
  if(!PrepareCopyDestination(game,dest,files,dirs,&buffer,&verify,&state_path,failure))return false;
  for(const auto& d:game.dirs) {
    const std::string path=dest+"/"+d;
    if(mkdir(path.c_str(),0777)) {
      int error=errno; struct stat st{};
      if(error!=EEXIST||lstat(path.c_str(),&st)||!S_ISDIR(st.st_mode)) {
        ImportCopyFail(failure,"create folder",d,error); return false;
      }
    }
  }
  for(const auto& file:game.files) {
    const std::string source=game.root+"/"+file.relative, target=dest+"/"+file.relative;
    int in=open(source.c_str(),O_RDONLY|O_NOFOLLOW);
    if(in<0) { ImportCopyFail(failure,"open source",file.relative); return false; }
    struct stat before{};
    if(fstat(in,&before)||!S_ISREG(before.st_mode)||before.st_size<0||static_cast<std::uint64_t>(before.st_size)!=file.size) {
      int error=errno; if(!error)error=ESTALE; close(in); ImportCopyFail(failure,"source changed",file.relative,error); return false;
    }
    int out=open(target.c_str(),O_RDWR|O_NOFOLLOW);
    if(out<0&&errno==ENOENT) out=open(target.c_str(),O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW,0644);
    if(out<0) { int error=errno; close(in); ImportCopyFail(failure,"create destination file",file.relative,error); return false; }
    struct stat current{};
    if(fstat(out,&current)||!S_ISREG(current.st_mode)||current.st_size<0||static_cast<std::uint64_t>(current.st_size)>file.size) {
      int error=errno; if(!error)error=EIO; close(in); close(out); ImportCopyFail(failure,"inspect destination file",file.relative,error); return false;
    }
    const std::uint64_t existing=static_cast<std::uint64_t>(current.st_size);
    if(existing&&!SamePrefix(source,target,existing,&buffer,&verify,failure)) { close(in); close(out); return false; }
    if(lseek(in,static_cast<off_t>(existing),SEEK_SET)<0||lseek(out,static_cast<off_t>(existing),SEEK_SET)<0) {
      int error=errno; close(in); close(out); ImportCopyFail(failure,"seek destination file",file.relative,error); return false;
    }
    std::uint64_t bytes=existing;
    bool ok=true;
    while(bytes<file.size) {
      const size_t want=static_cast<size_t>(std::min<std::uint64_t>(file.size-bytes,buffer.size()));
      ssize_t n; do { n=read(in,buffer.data(),want); } while(n<0&&errno==EINTR);
      if(n<=0) { ImportCopyFail(failure,"read source",file.relative,n<0?errno:EIO); ok=false; break; }
      size_t at=0;
      while(at<static_cast<size_t>(n)) {
        ssize_t written; do { written=write(out,buffer.data()+at,static_cast<size_t>(n)-at); } while(written<0&&errno==EINTR);
        if(written<=0) { ImportCopyFail(failure,"write destination",file.relative,written<0?errno:EIO); ok=false; break; }
        at+=static_cast<size_t>(written);
      }
      if(!ok)break;
      bytes+=static_cast<size_t>(n);
    }
    struct stat after{};
    if(ok&&(bytes!=file.size||fstat(in,&after)||before.st_size!=after.st_size||before.st_mtime!=after.st_mtime)) {
      int error=errno; if(!error)error=ESTALE; ImportCopyFail(failure,"source changed during copy",file.relative,error); ok=false;
    }
    if(ok&&fsync(out)) { ImportCopyFail(failure,"sync destination file",file.relative); ok=false; }
    const int in_close=close(in),out_close=close(out);
    if(ok&&in_close) { ImportCopyFail(failure,"close source",file.relative); ok=false; }
    if(ok&&out_close) { ImportCopyFail(failure,"close destination file",file.relative); ok=false; }
    if(!ok)return false;
  }
  if(unlink(state_path.c_str())) { ImportCopyFail(failure,"finish copy",state_path); return false; }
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
        ImportCopyFailure failure;
        if(!CopyImport(game,destination,&failure)) {
          StorageMessage("IMPORT\nCOPY FAILED: "+failure.step+"\n"+failure.path+"\nERRNO "+
                         std::to_string(failure.error)+" "+std::strerror(failure.error)+
                         "\nSOURCE KEPT. RETRY RESUMES A VERIFIED PARTIAL COPY.");
          break;
        }
      }
      orbisdesk::Candidate candidate; candidate.name=game.name; candidate.program=orbisdesk::UnixToWindows(destination+"/"+game.programs[exe]); candidate.folder=orbisdesk::WindowsFolder(candidate.program);
      if(AddGames(shell,{NewGame(candidate)},std::vector<CoverPick>(1),std::vector<bool>(1,false)))return;
      break;
    }
  }
}
