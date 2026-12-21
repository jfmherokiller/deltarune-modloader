#include "LiveCode.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <vector>
namespace RunnerEditor {
// Line grammar shared with the automation channel (declared in LiveCode.hpp).
bool LineNonce(std::string_view s) { return s.size() == LiveNonceHex && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }); }
bool LineRequestId(std::string_view s) { return !s.empty() && s.size() <= 64 && std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '-'; }); }
// '=' then percent-encoding outside [A-Za-z0-9._~-] (the same grammar as ScalarWrite.cpp).
bool LineField(std::string_view token, std::string& out, size_t max) {
    if (token.size() < 1 || token[0] != '=') return false;
    out.clear(); out.reserve(token.size() - 1);
    for (size_t i = 1; i < token.size(); ++i) {
        if (token[i] == '%') {
            if (i + 2 >= token.size()) return false;
            const auto hex = [](char c) -> int { if(c>='0'&&c<='9') return c-'0'; if(c>='A'&&c<='F') return c-'A'+10; if(c>='a'&&c<='f') return c-'a'+10; return -1; };
            int hi=hex(token[i+1]), lo=hex(token[i+2]); if(hi<0||lo<0) return false;
            char c=static_cast<char>(hi*16+lo); if (!c) return false; out += c; i += 2;
        } else if ((token[i]>='A'&&token[i]<='Z')||(token[i]>='a'&&token[i]<='z')||(token[i]>='0'&&token[i]<='9')||token[i]=='.'||token[i]=='_'||token[i]=='~'||token[i]=='-') out += token[i];
        else return false;
        if (out.size() > max) return false;
    }
    return true;
}
bool LineToken(std::string_view& line, std::string_view& out) { if(line.empty()) return false; auto n=line.find(' '); out=line.substr(0,n); line=n==std::string_view::npos?std::string_view{}:line.substr(n+1); return !out.empty() && (n==std::string_view::npos||!line.empty()); }
bool SameSecret(std::string_view a, std::string_view b) { if(a.size()!=b.size()||a.empty()) return false; unsigned char d=0; for(size_t i=0;i<a.size();++i)d|=a[i]^b[i];return !d; }
namespace {
bool Nonce(std::string_view s) { return LineNonce(s); }
bool Id(std::string_view s) { return LineRequestId(s); }
bool Field(std::string_view token, std::string& out, size_t max) { return LineField(token, out, max); }
bool Token(std::string_view& line, std::string_view& out) { return LineToken(line, out); }
bool Same(std::string_view a, std::string_view b) { return SameSecret(a, b); }
std::string Json(std::string_view s) { std::string r="\""; for(unsigned char c:s) { if(c=='"')r+="\\\""; else if(c=='\\')r+="\\\\"; else if(c=='\n')r+="\\n"; else if(c=='\r')r+="\\r"; else if(c=='\t')r+="\\t"; else if(c<32) r+="?"; else r+=char(c); } return r+'"'; }
const char* Op(LiveOp o) { return o==LiveOp::Session?"session":o==LiveOp::Apply?"apply":o==LiveOp::Revert?"revert":o==LiveOp::Release?"release":o==LiveOp::Heartbeat?"heartbeat":o==LiveOp::Decompile?"decompile":"status"; }
// Script and code entry names (gml_Script_x, gml_Object_obj_Step_0, scr_x).
bool CodeName(std::string_view s) { return !s.empty() && s.size() <= 200 && std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '@'; }); }
std::string Hex64(uint64_t v) { static const char* d = "0123456789abcdef"; std::string r(16, '0'); for (int i = 15; i >= 0; --i, v >>= 4) r[i] = d[v & 15]; return r; }
// Cuts compiler output to LiveErrorMax bytes on a UTF-8 boundary (the editor decodes strictly).
std::string Bounded(std::string text) {
    if (text.size() <= LiveErrorMax) return text;
    size_t n = LiveErrorMax;
    while (n && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
    text.resize(n); text += " [...]";
    return text;
}
}
bool ParseLiveRequest(std::string_view line, LiveRequest& out) {
    if(line.empty()||line.size()>LiveMaxRequest||line.back()!='\n'||line.find_first_of("\r\t")!=std::string_view::npos) return false;
    line.remove_suffix(1); LiveRequest q; std::string_view op;
    if(!Token(line,op))return false;
    if(op=="session") { if(!line.empty())return false; q.op=LiveOp::Session; out=std::move(q);return true; }
    std::string_view nonce,id; if(!Token(line,nonce)||!Token(line,id)||!Nonce(nonce)||!Id(id))return false;
    q.nonce=nonce;q.requestId=id;
    if(op=="release" || op=="heartbeat" || op=="status") {if(!line.empty())return false;q.op=op=="release"?LiveOp::Release:op=="heartbeat"?LiveOp::Heartbeat:LiveOp::Status;out=std::move(q);return true;}
    if(op=="revert") { std::string_view n; if(!Token(line,n)||!line.empty())return false; int x=0; auto r=std::from_chars(n.data(),n.data()+n.size(),x);if(r.ec!=std::errc{}||r.ptr!=n.data()+n.size()||x<1)return false;q.op=LiveOp::Revert;q.id=x;out=std::move(q);return true; }
    if(op=="decompile") { std::string_view target; if(!Token(line,target)||!line.empty()||!Field(target,q.target,256)||!CodeName(q.target))return false; q.op=LiveOp::Decompile;out=std::move(q);return true; }
    if(op!="apply")return false; std::string_view target,source;
    if(!Token(line,target)||!Token(line,source)||!line.empty()||!Field(target,q.target,256)||!Field(source,q.source,LiveSourceMax)||q.target.empty())return false;
    q.op=LiveOp::Apply;out=std::move(q);return true;
}
std::string DataDirFromCommandLine(std::wstring_view cmd, std::wstring_view gameDir) {
    std::vector<std::wstring> args; std::wstring cur; bool quoted=false, any=false;
    for(size_t i=0;i<cmd.size();++i) {
        wchar_t c=cmd[i];
        if(c==L'\\'&&i+1<cmd.size()&&cmd[i+1]==L'"'){cur+=L'"';++i;any=true;}
        else if(c==L'"'){quoted=!quoted;any=true;}
        else if(!quoted&&(c==L' '||c==L'\t')){if(any){args.push_back(cur);cur.clear();any=false;}}
        else{cur+=c;any=true;}
    }
    if(any)args.push_back(cur);
    auto lower=[](std::wstring s){for(auto& c:s)if(c>=L'A'&&c<=L'Z')c=wchar_t(c-L'A'+L'a');return s;};
    std::wstring file;
    for(size_t i=1;i+1<args.size();++i) if(lower(args[i])==L"-game"){file=args[i+1];break;}
    if(file.empty())return ".";
    for(auto& c:file)if(c==L'/')c=L'\\';
    const size_t slash=file.rfind(L'\\');
    std::wstring dir=slash==std::wstring::npos?L"":file.substr(0,slash);
    const bool absolute=(dir.size()>=2&&dir[1]==L':')||(!dir.empty()&&dir[0]==L'\\');
    if(absolute) {
        std::wstring root(gameDir); for(auto& c:root)if(c==L'/')c=L'\\';
        while(!root.empty()&&root.back()==L'\\')root.pop_back();
        if(root.empty())return "";
        if(lower(dir)==lower(root))return ".";
        if(dir.size()<=root.size()||lower(dir.substr(0,root.size()))!=lower(root)||dir[root.size()]!=L'\\')return "";
        dir=dir.substr(root.size()+1);
    }
    while(dir.size()>=2&&dir[0]==L'.'&&dir[1]==L'\\')dir=dir.substr(2);
    if(dir.empty()||dir==L".")return ".";
    std::string out;
    size_t start=0;
    while(start<=dir.size()) {
        size_t end=dir.find(L'\\',start); if(end==std::wstring::npos)end=dir.size();
        std::wstring part=dir.substr(start,end-start);
        if(part.empty()||part==L"."||part==L".."||part.size()>64)return "";
        for(wchar_t c:part) if(!((c>=L'a'&&c<=L'z')||(c>=L'A'&&c<=L'Z')||(c>=L'0'&&c<=L'9')||c==L'_'||c==L'-'||c==L'.'||c==L' '))return "";
        if(!out.empty())out+='/';
        for(wchar_t c:part)out+=char(c);
        start=end+1;
    }
    return out;
}
std::string EncodeLiveResponse(const LiveResponse& r) {
    std::string json="{\"protocol\":4,\"pid\":"+std::to_string(r.pid)+",\"op\":\""+Op(r.op)+"\",\"runnerType\":"+Json(r.runnerType)+
      ",\"liveCode\":"+(r.liveCode?"true":"false")+",\"request\":"+(r.requestId.empty()?"null":Json(r.requestId));
    if(r.op==LiveOp::Session) json+=",\"nonce\":"+(r.nonce.empty()?"null":Json(r.nonce));
    else json+=",\"id\":"+std::to_string(r.id)+",\"outcome\":"+Json(r.unknown?"unknown":r.applied?"applied":"rejected")+",\"duplicate\":"+(r.duplicate?"true":"false")+",\"code\":"+(r.code.empty()?"null":Json(r.code));
    if(r.op==LiveOp::Decompile) json+=",\"generated\":true,\"source\":"+(r.applied?Json(r.source):"null")+",\"entry\":"+(r.entry.empty()?"null":Json(r.entry))+
        ",\"bytes\":"+std::to_string(r.bytes)+",\"digest\":"+(r.applied?Json(Hex64(r.digest)):"null")+",\"body\":"+(r.body?"true":"false")+",\"owned\":"+(r.owned?"true":"false")+
        ",\"dataDir\":"+(r.dataDir.empty()?"null":Json(r.dataDir));
    json+=",\"sampledAt\":"+std::to_string(r.sampledAt)+",\"error\":"+(r.error.empty()?"null":Json(Bounded(r.error)))+"}\n";
    return json.size()<=LiveMaxResponse?json:std::string{};
}
const LiveResponse* LiveCodeWriter::Find(const std::string& id) const { for(auto& r:recent_)if(!r.requestId.empty()&&r.requestId==id)return &r;return nullptr; }
void LiveCodeWriter::Remember(const LiveResponse& r) { if(!r.requestId.empty()) {recent_[next_]=r;next_=(next_+1)%recent_.size();} }
bool LiveCodeWriter::Owns(int id) const { return std::find(replacements_.begin(), replacements_.begin()+replacementCount_, id) != replacements_.begin()+replacementCount_; }
void LiveCodeWriter::Forget(int id) {
    auto end = replacements_.begin()+replacementCount_, it = std::find(replacements_.begin(), end, id);
    if (it != end) { std::move(it+1, end, it); --replacementCount_; }
}
// Newest first, so stacked replacements of one target unwind in order.
void LiveCodeWriter::RevertAll() { for(size_t i=replacementCount_;i;--i) {std::string err;backend_.Revert(replacements_[i-1],err);} replacementCount_=0; leaseHeartbeat_=0; }
void LiveCodeWriter::ExpireLease(uint64_t now) {
    // The game thread did not run for a while: the editor could not have renewed the lease
    // through it either, so the pause is not held against the editor.
    if (lastTick_ && now - lastTick_ > 1000 && leaseHeartbeat_) leaseHeartbeat_ += now - lastTick_;
    lastTick_ = now;
    if(replacementCount_ && leaseHeartbeat_ && now - leaseHeartbeat_ >= LiveLeaseMilliseconds) RevertAll();
}
LiveResponse LiveCodeWriter::Handle(RunnerType runner, const LiveRequest& q, uint64_t now) {
    LiveResponse r; r.op=q.op;r.pid=GetCurrentProcessId();r.requestId=q.requestId;r.sampledAt=EpochMilliseconds();r.runnerType=runner==RunnerType::VM?"vm":runner==RunnerType::YYC?"yyc":"unknown";
    std::string ready; r.liveCode=backend_.Ready(ready);
    if(q.op==LiveOp::Session) { r.nonce=nonce_; if(!r.liveCode)r.error=ready.empty()?"In-game compiler is still starting or unavailable":ready; return r; }
    if(!Same(q.nonce,nonce_)){r.code="session";r.error="Session nonce does not match this process; reconnect";return r;}
    if(q.op==LiveOp::Status) { if(const auto* old=Find(q.requestId)){r=*old;r.op=LiveOp::Status;r.duplicate=true;return r;} r.code="notFound";r.unknown=true;r.error="No result is recorded for this request";return r; }
    if(const auto* old=Find(q.requestId)){r=*old;r.duplicate=true;return r;}
    // Release and revert stay possible while the compiler is unavailable: undoing never compiles.
    if(q.op==LiveOp::Release){RevertAll();r.applied=true;Remember(r);return r;}
    std::string err;
    if(q.op==LiveOp::Revert){
        r.id=q.id;
        // Only replacements made through this channel: other plugins share the GmlRuntime.
        if(!Owns(q.id)) {r.code="revert";r.error="No live replacement "+std::to_string(q.id)+" was made by this editor session";Remember(r);return r;}
        r.applied=backend_.Revert(q.id,err); if(r.applied) Forget(q.id);
        if(!r.applied){r.code="revert";r.error=err.empty()?"Live revert failed":err;}
        Remember(r);return r;
    }
    if(q.op==LiveOp::Heartbeat){leaseHeartbeat_=now;r.applied=true;Remember(r);return r;}
    if(q.op==LiveOp::Decompile){
        // Read-only and not remembered. YYC game code is native: refused before the runtime is asked.
        if(runner!=RunnerType::VM){r.code="unsupported";r.error=runner==RunnerType::YYC?"Live decompilation needs the VM runner; this game is YYC (compiled native code has no bytecode)":"Live decompilation needs the VM runner; the runner type is not known yet";return r;}
        if(!r.liveCode){r.code="unavailable";r.error=ready.empty()?"Live code is unavailable":ready;return r;}
        LiveDecompiled d;
        if(!backend_.Decompile(q.target,d,err)){r.code="decompile";r.error=err.empty()?"Live decompilation failed":err;return r;}
        if(d.source.size()>LiveDecompileMax){r.code="tooLarge";r.error="The decompiled code is "+std::to_string(d.source.size())+" bytes, more than the "+std::to_string(LiveDecompileMax)+" Runner Studio shows";return r;}
        r.applied=true;r.source=std::move(d.source);r.entry=std::move(d.entry);r.dataDir=std::move(d.dataDir);r.bytes=d.bytes;r.digest=d.digest;r.body=d.body;r.id=d.liveId;r.owned=d.liveId>0&&Owns(d.liveId);
        return r;
    }
    if(!r.liveCode){r.code="unavailable";r.error=ready.empty()?"Live code is unavailable":ready;Remember(r);return r;}
    if(replacementCount_>=replacements_.size()){r.code="limit";r.error="Too many live replacements in this session; revert some first";Remember(r);return r;}
    r.id=backend_.Apply(q.target,q.source,err); r.applied=r.id>0;
    if(r.applied) {replacements_[replacementCount_++]=r.id; leaseHeartbeat_=now;}
    else {r.code="apply";r.error=err.empty()?"Live replacement failed":err;}
    Remember(r);return r;
}
}
