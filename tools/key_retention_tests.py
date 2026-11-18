#!/usr/bin/env python3
"""Fault-inject the actual rememberDataKey function without Android/key writes."""
from pathlib import Path
import subprocess
import tempfile

source=(Path(__file__).resolve().parents[1]/'components/vold/KeyUtil.cpp').read_text()
start=source.index('static void rememberDataKey(')
end=source.index('\nextern "C"',start)
function=source[start:end]
fixture=r'''
#include <cassert>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <sys/vfs.h>
using key_serial_t=int;
using KeyBuffer=std::vector<unsigned char>;
struct EncryptionPolicy { std::string key_raw_ref; };
struct fscrypt_provisioning_key_payload { unsigned type; unsigned char raw[]; };
constexpr int FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER=2, KEY_SPEC_PROCESS_KEYRING=-2;
static std::map<std::string,key_serial_t> data_provisioning_keys;
static fsid_t data_provisioning_fsid{}, fake_fsid{};
static int new_id=1, stat_result=0;
static std::vector<int> unlinked;
static int fake_fstatfs(int, struct statfs* fs) { fs->f_fsid=fake_fsid; return stat_result; }
#define fstatfs fake_fstatfs
#define PLOG(level) std::ostringstream()
static std::string keyrefstring(const std::string& key) { return key; }
static int add_key(const char*,const char*,const void*,size_t,int) { return new_id; }
static void unlinkDataProvisioningKey(int id) { if(id>=0) unlinked.push_back(id); }
static void clearDataProvisioningKeys() { for(auto e:data_provisioning_keys) unlinkDataProvisioningKey(e.second); data_provisioning_keys.clear(); }
'''
checks=r'''
int main() {
    EncryptionPolicy policy{"key"}; KeyBuffer key(32,1);
    data_provisioning_keys["key"]=42; new_id=-1;
    rememberDataKey(0,policy,key);
    assert(data_provisioning_keys.at("key")==42 && unlinked.empty());
    data_provisioning_keys.clear(); rememberDataKey(0,policy,key);
    assert(data_provisioning_keys.empty() && unlinked.empty());
    data_provisioning_keys["key"]=42; new_id=43;
    rememberDataKey(0,policy,key);
    assert(data_provisioning_keys.at("key")==43 && unlinked==std::vector<int>{42});
    unlinked.clear(); rememberDataKey(0,policy,key);
    assert(data_provisioning_keys.at("key")==43 && unlinked.empty());
    stat_result=-1; new_id=44; rememberDataKey(0,policy,key);
    assert(data_provisioning_keys.at("key")==43 && unlinked.empty());
    stat_result=0; memset(&fake_fsid,1,sizeof(fake_fsid)); new_id=-1;
    rememberDataKey(0,policy,key);
    assert(data_provisioning_keys.empty() && unlinked==std::vector<int>{43});
}
'''
with tempfile.TemporaryDirectory(prefix='fox-key-retention-') as work:
    file=Path(work)/'check.cpp'; binary=Path(work)/'check'
    file.write_text(fixture+function+checks)
    subprocess.run(['c++','-std=gnu++17','-Wall','-Wextra','-Werror',str(file),'-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
print('PASS: failure preserves old handle; no invalid entries; replacement, reuse, stat failure and filesystem-change cleanup')
