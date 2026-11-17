// Byte-preserving ABX editor: only the DSU package's enabled attribute changes.
struct DsuSetting { size_t insert=0, value=0; int state=0, enabledKey=-1; };
static DsuSetting dsuSetting(const std::string& bytes) {
    check(bytes.size()>4 && bytes.compare(0,4,std::string("ABX\0",4))==0,"Unsupported package-settings format");
    size_t pos=4; std::vector<std::string> strings;
    auto number=[&](size_t n)->uint64_t { check(n<=8 && pos+n<=bytes.size(),"Truncated ABX"); uint64_t v=0; while(n--) v=(v<<8)|(unsigned char)bytes[pos++]; return v; };
    auto utf=[&](){ size_t n=number(2); check(pos+n<=bytes.size(),"Truncated ABX string"); auto s=bytes.substr(pos,n); pos+=n; return s; };
    auto intern=[&](){ size_t id=number(2); if(id==65535) { auto s=utf(); strings.push_back(s); return s; } check(id<strings.size(),"Invalid ABX string index"); return strings[id]; };
    std::string tag,package; DsuSetting current; bool found=false; DsuSetting result;
    auto finish=[&](){ if(tag=="pkg" && package=="com.android.dynsystem") { check(!found,"Duplicate DSU package setting"); found=true; current.insert=pos; result=current; } };
    while(pos<bytes.size()) {
        size_t tokenPos=pos; unsigned event=number(1), token=event&15, type=event&240;
        if(token!=15) { size_t after=pos; pos=tokenPos; finish(); pos=after; tag.clear(); package.clear(); current={}; }
        if(token==0 || token==1) continue;
        if(token==2 || token==3) { auto name=intern(); if(token==2) {tag=name; auto it=std::find(strings.begin(),strings.end(),"enabled"); if(it!=strings.end()) current.enabledKey=it-strings.begin();} continue; }
        if(token==15) {
            auto key=intern(); size_t valuePos=pos; std::string value; uint64_t numeric=0;
            if(type==32) value=utf(); else if(type==48) value=intern();
            else if(type==64 || type==80) {size_t n=number(2); check(pos+n<=bytes.size(),"Truncated ABX bytes"); pos+=n;}
            else if(type==96 || type==112 || type==160) numeric=number(4);
            else if(type==128 || type==144 || type==176) numeric=number(8);
            else check(type==16 || type==192 || type==208,"Unsupported ABX attribute");
            if(key=="name") package=value;
            if(key=="enabled") {check(type==96 || type==112,"Unsupported enabled attribute type"); current.value=valuePos; current.state=numeric;}
            auto it=std::find(strings.begin(),strings.end(),"enabled"); if(it!=strings.end()) current.enabledKey=it-strings.begin();
            continue;
        }
        check(token>=4 && token<=10,"Unsupported ABX token");
        if(type==32) utf(); else if(type==48) intern(); else check(type==16,"Unsupported ABX text");
    }
    check(found,"DSU package has no saved settings; no change made"); return result;
}
static void protectMain(bool enable) {
    hostData(); const std::string path="/data/system/users/0/package-restrictions.xml";
    check(!exists(path+".bak"),"Android package-settings backup pending; boot main ROM first");
    struct stat st{}; check(!lstat(path.c_str(),&st) && S_ISREG(st.st_mode) && st.st_size<16*1024*1024,"Invalid package settings");
    auto original=text(path); auto setting=dsuSetting(original); int wanted=3;
    if(enable) {
        if(!exists(prefs+"dsu-package.backup")) {
            writeFile(prefs+"dsu-package.backup",original);
            writeFile(prefs+"dsu-package.previous",std::to_string(setting.state));
        }
    } else {
        check(regular(prefs+"dsu-package.previous"),"No saved protection state");
        wanted=std::stoi(text(prefs+"dsu-package.previous")); check(wanted>=0 && wanted<=4,"Invalid saved package state");
    }
    auto changed=original;
    if(setting.value) { for(int i=0;i<4;i++) changed[setting.value+i]=char((unsigned(wanted)>>(24-8*i))&255); }
    else {
        check(setting.enabledKey>=0 && setting.enabledKey<65535,"Cannot safely insert enabled state");
        std::string attr; attr+=char(0x6f); attr+=char(setting.enabledKey>>8); attr+=char(setting.enabledKey); attr.append(3,'\0'); attr+=char(wanted);
        changed.insert(setting.insert,attr);
    }
    check(dsuSetting(changed).state==wanted,"Package-settings validation failed");
    std::string staging=path+".fox-new"; check(!exists(staging),"Unfinished protection write");
    writeFile(staging,changed); check(!chown(staging.c_str(),st.st_uid,st.st_gid) && !chmod(staging.c_str(),st.st_mode&0777),"Preserve package-settings ownership");
    char context[512]; auto len=lgetxattr(path.c_str(),"security.selinux",context,sizeof(context));
    check(len>0 && !lsetxattr(staging.c_str(),"security.selinux",context,len,0),"Preserve package-settings label");
    check(!rename(staging.c_str(),path.c_str()),"Commit package settings");
    int directory=open("/data/system/users/0",O_RDONLY|O_DIRECTORY); if(directory>=0) {fsync(directory); close(directory);}
    check(dsuSetting(text(path)).state==wanted,"Protection readback failed");
    writeFile(prefs+"dsu-protection",enable?"enabled":"disabled");
}
