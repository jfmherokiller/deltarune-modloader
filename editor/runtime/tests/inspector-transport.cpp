// Synthetic real Win32 pipe/lifecycle tests; never load/contact a game.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "../source/InspectorBridge.hpp"
#include "../source/TcpRelay.hpp"
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <aclapi.h>
#include <vector>
using namespace RunnerEditor;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static HANDLE Connect() {
    const auto name = InspectorPipeName(GetCurrentProcessId());
    const auto end = GetTickCount64() + 2000;
    do {
        HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        Sleep(2);
    } while (GetTickCount64() < end);
    CHECK(false); return INVALID_HANDLE_VALUE;
}
static void Send(HANDLE h, const std::string& text) {
    DWORD n = 0;
    CHECK(WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &n, nullptr));
    CHECK(n == text.size());
}
static std::string Read(HANDLE h) {
    std::string text;
    char data[8192]; DWORD n;
    while (ReadFile(h, data, sizeof(data), &n, nullptr) && n) {
        text.append(data,n);
        if (text.back() == '\n') break;
    }
    CHECK(text.size() <= InspectorMaxResponse);
    return text;
}
static std::shared_ptr<InspectJob> TakeAt(InspectorBridge& b, int line) {
    const auto end = GetTickCount64() + 500;
    do { auto j = b.Take(); if (j) return j; Sleep(1); } while (GetTickCount64() < end);
    fprintf(stderr, "FAIL line %d: no job taken\n", line); exit(1);
}
#define Wait(b) TakeAt(b, __LINE__)
static InspectResponse Fixture(const InspectRequest& request) {
    InspectResponse r; r.request = request; r.pid = GetCurrentProcessId();
    r.sampledAt = EpochMilliseconds(); r.sampledTick = GetTickCount64();
    r.hasRoom = true; r.room = "SYNTHETIC_INSPECTOR_TEST";
    if (request.offset == 0) {
        InspectItem item;
        if (request.kind == InspectKind::Instances) { item.id = 100001; item.object = "obj_SYNTHETIC"; }
        else { item.name = "SYNTHETIC_exact_integer"; item.type = "int64"; item.value = "9223372036854775807"; item.builtin = request.kind == InspectKind::Instance; }
        r.items.push_back(item);
    }
    return r;
}
int main(int argc, char** argv) {
    InspectorBridge b;
    CHECK(b.Start());
    InspectorBridge duplicate;
    CHECK(!duplicate.Start());
    if (argc == 2 && std::string(argv[1]) == "--serve-synthetic") {
        std::atomic<bool> finish{false};
        std::thread sampler([&] { while (!finish) { if (auto job = b.Take()) b.Complete(job, Fixture(job->request)); Sleep(1); } });
        // Mutate echo: proves the editor's encoder against the production parser. Not a writer.
        InspectorBridge mutate(InspectorChannel::Mutate); CHECK(mutate.Start());
        std::thread writer([&] { while (!finish) {
            if (auto job = mutate.Take()) {
                const auto& q = job->mutate;
                MutateResponse r; r.op = q.op; r.pid = GetCurrentProcessId(); r.requestId = q.requestId; r.sampledAt = EpochMilliseconds();
                r.runnerType = "vm"; r.room = q.room; r.hasRoom = true; r.backend = "SYNTHETIC/echo";
                if (q.op == MutateOp::Session) { r.nonce = std::string(32, 'c'); r.writeScalars = r.writeBuiltins = true; }
                else {
                    r.outcome = MutateOutcome::Applied; r.matches = true;
                    r.hasBefore = r.hasAfter = true; r.before.type = r.after.type = q.type;
                    r.before.value = q.expected; r.after.value = q.name + "|" + q.object + "|" + (q.builtin ? "builtin" : "dynamic") + "|" + std::to_string(q.target) + "|" + q.value;
                }
                mutate.Complete(job, EncodeMutateResponse(r));
            }
            Sleep(1);
        } });
        TcpRelay relay;
        const bool relayed = RunningUnderWine() && relay.Start();
        printf("SYNTHETIC_INSPECTOR_READY pid=%lu relay=%d - fixture only, NOT a game\n", GetCurrentProcessId(), relayed ? 1 : 0); fflush(stdout);
        char command[16]{}; fgets(command, sizeof(command), stdin);
        if (relayed) CHECK(relay.Stop());
        finish = true; sampler.join(); writer.join(); CHECK(mutate.Stop()); CHECK(b.Stop()); return 0;
    }
    HANDLE c = Connect();
    PSECURITY_DESCRIPTOR descriptor=nullptr; PACL acl=nullptr;
    CHECK(GetSecurityInfo(c,SE_KERNEL_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,&acl,nullptr,&descriptor)==ERROR_SUCCESS);
    CHECK(acl && acl->AceCount==1);
    void* rawAce=nullptr; CHECK(GetAce(acl,0,&rawAce));
    auto ace=static_cast<ACCESS_ALLOWED_ACE*>(rawAce); CHECK(ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE);
    HANDLE token=nullptr; CHECK(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token));
    DWORD size=0; GetTokenInformation(token,TokenUser,nullptr,0,&size);
    std::vector<unsigned char> tokenData(size);
    CHECK(GetTokenInformation(token,TokenUser,tokenData.data(),size,&size));
    CHECK(EqualSid(&ace->SidStart,reinterpret_cast<TOKEN_USER*>(tokenData.data())->User.Sid));
    LocalFree(descriptor); CloseHandle(token);
    Send(c, "instance 42 "); Sleep(10); CHECK(!b.Take()); Send(c, "0\n");
    auto job = Wait(b);
    CHECK(job->request.target == 42 && job->request.kind == InspectKind::Instance);
    CHECK(!b.Take());
    b.Complete(job, Fixture(job->request));
    auto text = Read(c); CHECK(text.find("\"target\":42") != std::string::npos); CloseHandle(c);
    // Invalid/oversized/multiple commands cannot reach the callback.
    for (const std::string command : {std::string("eval 0\n"), std::string(129, 'a'), std::string("globals 0\ninstances 0\n")}) {
        c = Connect(); Send(c,command); CHECK(Read(c).empty()); CHECK(!b.Take()); CloseHandle(c);
    }
    // Deadline expires before callback: never dispatch late work.
    c = Connect(); Send(c,"globals 0\n"); Sleep(750);
    CHECK(!b.Take()); text = Read(c);
    CHECK(text.find("\"error\":\"Inspector request expired\"") != std::string::npos);
    CHECK(text.find("\"items\":[],\"hasMore\":false") != std::string::npos); CloseHandle(c);
    // A timed-out dispatched job blocks new dispatch until completed; no stack lifetime hazards.
    c = Connect(); Send(c,"globals 0\n"); job = Wait(b); Sleep(750); Read(c); CloseHandle(c);
    c = Connect(); Send(c,"instances 0\n"); text = Read(c);
    CHECK(text.find("Inspector busy") != std::string::npos); CHECK(!b.Take()); CloseHandle(c);
    b.Complete(job, Fixture(job->request));
    c = Connect(); Send(c,"instances 0\n"); job = Wait(b); b.Complete(job,Fixture(job->request));
    text = Read(c); CHECK(text.find("obj_SYNTHETIC") != std::string::npos); CloseHandle(c);
    // Closing a queued request cancels it before a later callback.
    c = Connect(); Send(c,"globals 0\n"); Sleep(10); CloseHandle(c); Sleep(40); CHECK(!b.Take());
    // A nonreading peer and a large response cannot stall shutdown.
    c = Connect(); Send(c,"globals 0\n"); job=Wait(b);
    auto large=Fixture(job->request); large.items.clear();
    for(int i=0;i<64;++i) large.items.push_back({std::to_string(i),"string",std::string(512,'x')});
    b.Complete(job,std::move(large)); Sleep(10);
    CHECK(b.Stop()); CloseHandle(c);
    for (int i = 0; i < 20; ++i) {
        InspectorBridge idle; CHECK(idle.Start());
        const auto start = GetTickCount64(); CHECK(idle.Stop()); CHECK(GetTickCount64()-start < 1500);
    }
    InspectorBridge slow; CHECK(slow.Start()); c = Connect(); Send(c,"globals ");
    const auto start = GetTickCount64(); CHECK(slow.Stop()); CHECK(GetTickCount64()-start < 1500); CloseHandle(c);
    InspectorBridge parked; CHECK(parked.Start()); c = Connect(); Send(c,"globals 0\n"); job = Wait(parked);
    CHECK(parked.Stop()); parked.Complete(job,Fixture(job->request)); CloseHandle(c);
    // Cheat Engine pipe: separate name, address-bearing jobs, uint32 length-prefixed frame.
    {
        InspectorBridge editor; CHECK(editor.Start());
        InspectorBridge ce(true); CHECK(ce.Start());
        const auto ceName = CheatEnginePipeName(GetCurrentProcessId());
        CHECK(ceName != InspectorPipeName(GetCurrentProcessId()));
        HANDLE h = CreateFileW(ceName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        Send(h,"globals 0\n"); auto cj = Wait(ce); CHECK(cj->request.addresses); CHECK(!editor.Take());
        auto fixture = Fixture(cj->request); fixture.items[0].address = 0xABCDEF; ce.Complete(cj, fixture);
        uint32_t length = 0; DWORD got = 0;
        CHECK(ReadFile(h,&length,4,&got,nullptr) && got == 4 && length > 0 && length <= InspectorMaxResponse);
        std::string body(length,'\0'); DWORD at = 0;
        while (at < length && ReadFile(h,body.data()+at,length-at,&got,nullptr) && got) at += got;
        CHECK(at == length && body.back() == '\n');
        CHECK(body.find("\"addresses\":true") != std::string::npos && body.find("0xABCDEF") != std::string::npos);
        CloseHandle(h); CHECK(ce.Stop()); CHECK(editor.Stop());
    }
    // Mutate pipe (ROADMAP 13): separate name, larger bounded lines, parsed before queueing,
    // and an honest outcome when the transport gives up.
    {
        InspectorBridge editor; CHECK(editor.Start());
        InspectorBridge mutate(InspectorChannel::Mutate); CHECK(mutate.Start());
        const auto name = MutatePipeName(GetCurrentProcessId());
        CHECK(name != InspectorPipeName(GetCurrentProcessId()) && name != CheatEnginePipeName(GetCurrentProcessId()));
        auto open = [&] {
            const auto end = GetTickCount64() + 2000;
            do {
                HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h != INVALID_HANDLE_VALUE) return h;
                Sleep(2);
            } while (GetTickCount64() < end);
            CHECK(false); return INVALID_HANDLE_VALUE;
        };
        const std::string nonce(32, 'a');
        const std::string write = "write " + nonce + " req-1 =room global = dynamic =" + std::string(250, 'n') + " real =1 =2\n";
        HANDLE h = open(); Send(h, write); auto mj = Wait(mutate);
        CHECK(mj->mutate.op == MutateOp::Write && mj->mutate.name.size() == 250 && mj->mutate.requestId == "req-1" && !editor.Take());
        mutate.Complete(mj, std::string("{\"protocol\":3,\"op\":\"write\"}\n"));
        CHECK(Read(h) == "{\"protocol\":3,\"op\":\"write\"}\n"); CloseHandle(h);
        for (const std::string& bad : {std::string("globals 0\n"), std::string("session extra\n"), std::string("write ") + nonce + " r =room global = dynamic =x array =1 =2\n",
                std::string(MutateMaxRequest + 1, 'a'), std::string("session\nsession\n")}) {
            h = open(); Send(h, bad); CHECK(Read(h).empty()); CHECK(!mutate.Take()); CloseHandle(h);
        }
        h = open(); Send(h, "status " + nonce + " req-2\n"); Sleep(750); CHECK(!mutate.Take());
        auto text = Read(h); CHECK(text.find("\"outcome\":\"rejected\"") != std::string::npos && text.find("\"code\":\"expired\"") != std::string::npos); CloseHandle(h);
        h = open(); Send(h, write); mj = Wait(mutate); Sleep(750);
        text = Read(h); CHECK(text.find("\"outcome\":\"unknown\"") != std::string::npos && text.find("\"code\":\"timeout\"") != std::string::npos); CloseHandle(h);
        mutate.Complete(mj, std::string("late\n")); // late completion after the deadline is dropped safely
        CHECK(mutate.Stop()); CHECK(editor.Stop());
    }
    // Live pipe (ROADMAP 16): a 64 KiB body survives percent-encoding in one line, and a slow
    // game-thread compile (longer than the inspect/mutate deadline) still gets its reply.
    {
        InspectorBridge live(InspectorChannel::Live); CHECK(live.Start());
        const auto name = LivePipeName(GetCurrentProcessId());
        CHECK(name != MutatePipeName(GetCurrentProcessId()) && name != InspectorPipeName(GetCurrentProcessId()));
        auto open = [&] {
            const auto end = GetTickCount64() + 2000;
            do {
                HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h != INVALID_HANDLE_VALUE) return h;
                Sleep(2);
            } while (GetTickCount64() < end);
            CHECK(false); return INVALID_HANDLE_VALUE;
        };
        std::string encoded = "=";
        for (size_t i = 0; i < LiveSourceMax; ++i) encoded += (i % 2) ? "%20" : "x";
        const std::string apply = "apply " + std::string(32, 'a') + " req-1 =gml_Object_obj_x_Step_0 " + encoded + "\n";
        CHECK(apply.size() <= LiveMaxRequest && apply.size() > MutateMaxRequest * 40);
        HANDLE h = open(); Send(h, apply); auto job = Wait(live);
        CHECK(job->live.op == LiveOp::Apply && job->live.source.size() == LiveSourceMax && job->live.target == "gml_Object_obj_x_Step_0");
        Sleep(1500); // a compile slower than the 650 ms inspect deadline
        live.Complete(job, std::string("{\"protocol\":4,\"op\":\"apply\"}\n"));
        CHECK(Read(h) == "{\"protocol\":4,\"op\":\"apply\"}\n"); CloseHandle(h);
        // one byte over the body limit is refused before anything is queued
        h = open(); Send(h, "apply " + std::string(32, 'a') + " req-2 =t =" + std::string(LiveSourceMax + 1, 'x') + "\n");
        CHECK(Read(h).empty()); CHECK(!live.Take()); CloseHandle(h);
        CHECK(live.Stop());
    }
    // Wine/Proton loopback relay: token, channel and single-line checks happen before any pipe work.
    if (RunningUnderWine()) {
        InspectorBridge editor; CHECK(editor.Start());
        TcpRelay relay; CHECK(relay.Start()); CHECK(relay.Port() != 0 && relay.Token().size() == 64);
        const auto registry = relay.RegistryFile();
        CHECK(!registry.empty() && GetFileAttributesW(registry.c_str()) != INVALID_FILE_ATTRIBUTES);
        {   // the registry names the Unix process so Linux clients can detect stale entries
            HANDLE f = CreateFileW(registry.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            char json[512]{}; DWORD got = 0; CHECK(f != INVALID_HANDLE_VALUE && ReadFile(f, json, sizeof(json) - 1, &got, nullptr));
            CloseHandle(f);
            CHECK(strstr(json, "\"scope\":\"") && strstr(json, "\"unixPid\":") && strstr(json, "\"unixStart\":\""));
            const auto dash = registry.find_last_of(L'-');
            CHECK(dash != std::wstring::npos && registry.size() == dash + 1 + 32 + 5); // -<128-bit hex>.json
        }
        auto exchange = [&](const std::string& text, bool serve) {
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); CHECK(s != INVALID_SOCKET);
            sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(relay.Port());
            CHECK(connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
            CHECK(send(s, text.data(), static_cast<int>(text.size()), 0) == static_cast<int>(text.size()));
            std::thread worker;
            if (serve) worker = std::thread([&] { auto j = Wait(editor); editor.Complete(j, Fixture(j->request)); });
            std::string out; char buf[8192]; int n;
            while ((n = recv(s, buf, sizeof(buf), 0)) > 0) out.append(buf, n);
            if (worker.joinable()) worker.join();
            closesocket(s); return out;
        };
        const std::string head = "RUNNER-RELAY/1 " + relay.Token();
        auto text = exchange(head + " inspect\ninstances 0\n", true);
        CHECK(text.find("obj_SYNTHETIC") != std::string::npos && text.back() == '\n');
        std::string wrong = relay.Token(); wrong[0] = wrong[0] == '0' ? '1' : '0';
        CHECK(exchange("RUNNER-RELAY/1 " + wrong + " inspect\ninstances 0\n", false).empty()); CHECK(!editor.Take());
        CHECK(exchange(head + " inspect\nglobals 0\ninstances 0\n", false).empty()); CHECK(!editor.Take());
        CHECK(exchange(head + " cheatengine\nglobals 0\n", false).empty()); CHECK(!editor.Take());
        CHECK(exchange(head + " snapshot\n", false).empty()); // no telemetry pipe in this process
        {   // mutate channel: a request longer than an inspect line is forwarded intact
            InspectorBridge mutate(InspectorChannel::Mutate); CHECK(mutate.Start());
            const std::string line = "write " + std::string(32, 'b') + " r1 =room global = dynamic =" + std::string(200, 'v') + " int64 =1 =2\n";
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); CHECK(s != INVALID_SOCKET);
            sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(relay.Port());
            CHECK(connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
            const std::string all = head + " mutate\n" + line;
            CHECK(send(s, all.data(), static_cast<int>(all.size()), 0) == static_cast<int>(all.size()));
            auto j = Wait(mutate); CHECK(j->mutate.name.size() == 200 && j->mutate.type == "int64");
            mutate.Complete(j, std::string("{\"protocol\":3}\n"));
            std::string out; char buf[512]; int n;
            while ((n = recv(s, buf, sizeof(buf), 0)) > 0) out.append(buf, n);
            closesocket(s); CHECK(out == "{\"protocol\":3}\n"); CHECK(mutate.Stop());
        }
        {   // live channel: a 64 KiB percent-encoded body is relayed, and a slow compile is waited for
            InspectorBridge live(InspectorChannel::Live); CHECK(live.Start());
            std::string line = "apply " + std::string(32, 'b') + " r2 =gml_Script_scr_x =";
            for (size_t i = 0; i < LiveSourceMax; ++i) line += "%7B";
            line += "\n";
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); CHECK(s != INVALID_SOCKET);
            sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(relay.Port());
            CHECK(connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
            const std::string all = head + " live\n" + line;
            for (size_t sent = 0; sent < all.size();) { const int n = send(s, all.data() + sent, static_cast<int>(all.size() - sent), 0); CHECK(n > 0); sent += n; }
            auto j = Wait(live); CHECK(j->live.source == std::string(LiveSourceMax, '{'));
            Sleep(1500);
            live.Complete(j, std::string("{\"protocol\":4}\n"));
            std::string out; char buf[512]; int n;
            while ((n = recv(s, buf, sizeof(buf), 0)) > 0) out.append(buf, n);
            closesocket(s); CHECK(out == "{\"protocol\":4}\n"); CHECK(live.Stop());
        }
        CHECK(relay.Stop()); CHECK(GetFileAttributesW(registry.c_str()) == INVALID_FILE_ATTRIBUTES);
        {   // another relay replaced the entry under the same name (same prefix and Wine PID, e.g.
            // a restarted process reusing the PID): Stop leaves it alone
            TcpRelay first; CHECK(first.Start());
            const auto file = first.RegistryFile();
            HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            const std::string other = "{\"protocol\":1,\"pid\":1,\"port\":1,\"token\":\"" + std::string(64, 'c') + "\"}\n";
            DWORD put = 0; CHECK(f != INVALID_HANDLE_VALUE && WriteFile(f, other.data(), static_cast<DWORD>(other.size()), &put, nullptr));
            CloseHandle(f);
            CHECK(first.Stop()); CHECK(GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES);
            DeleteFileW(file.c_str());
        }
        {   // Wine PIDs repeat across prefixes. Two relays with the same Wine PID (this process) in
            // different prefixes publish separate, independently readable entries; the scope is a
            // stable hash of the prefix that never exposes its path.
            wchar_t saved[1024]{};
            const DWORD savedLength = GetEnvironmentVariableW(L"WINEPREFIX", saved, 1024);
            CHECK(savedLength < 1024);
            auto readEntry = [](const std::wstring& file) {
                HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
                char json[512]{}; DWORD got = 0; CHECK(f != INVALID_HANDLE_VALUE && ReadFile(f, json, sizeof(json) - 1, &got, nullptr));
                CloseHandle(f); return std::string(json, got);
            };
            auto scopeOf = [](const std::wstring& file) { return file.substr(file.size() - 5 - 32, 32); };
            CHECK(SetEnvironmentVariableW(L"WINEPREFIX", L"/synthetic/prefix-alpha"));
            TcpRelay alpha; CHECK(alpha.Start());
            CHECK(SetEnvironmentVariableW(L"WINEPREFIX", L"/synthetic/prefix-beta"));
            TcpRelay beta; CHECK(beta.Start());
            const auto alphaFile = alpha.RegistryFile(), betaFile = beta.RegistryFile();
            const std::wstring samePid = L"\\RunnerEditor-" + std::to_wstring(GetCurrentProcessId()) + L"-";
            CHECK(alphaFile.find(samePid) != std::wstring::npos && betaFile.find(samePid) != std::wstring::npos);
            CHECK(alphaFile != betaFile && scopeOf(alphaFile) != scopeOf(betaFile));
            CHECK(GetFileAttributesW(alphaFile.c_str()) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW(betaFile.c_str()) != INVALID_FILE_ATTRIBUTES);
            const auto alphaJson = readEntry(alphaFile), betaJson = readEntry(betaFile);
            const std::wstring alphaScopeW = scopeOf(alphaFile), betaScopeW = scopeOf(betaFile);
            const std::string alphaScope(alphaScopeW.begin(), alphaScopeW.end()), betaScope(betaScopeW.begin(), betaScopeW.end());
            CHECK(alphaJson.find("\"scope\":\"" + alphaScope + "\"") != std::string::npos && alphaJson.find(alpha.Token()) != std::string::npos);
            CHECK(betaJson.find("\"scope\":\"" + betaScope + "\"") != std::string::npos && betaJson.find(beta.Token()) != std::string::npos);
            CHECK(alphaJson.find("prefix-alpha") == std::string::npos && betaJson.find("prefix-beta") == std::string::npos);
            CHECK(alphaJson.find("\"port\":" + std::to_string(alpha.Port()) + ",") != std::string::npos &&
                  betaJson.find("\"port\":" + std::to_string(beta.Port()) + ",") != std::string::npos);
            // Each relay keeps answering its own token: the entries are independently usable.
            auto ping = [](unsigned short port, const std::string& token) {
                SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); CHECK(s != INVALID_SOCKET);
                sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(port);
                CHECK(connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
                const std::string line = "RUNNER-RELAY/1 " + token + " ping\n";
                CHECK(send(s, line.data(), static_cast<int>(line.size()), 0) == static_cast<int>(line.size()));
                std::string out; char buf[64]; int n;
                while ((n = recv(s, buf, sizeof(buf), 0)) > 0) out.append(buf, n);
                closesocket(s); return out;
            };
            CHECK(ping(alpha.Port(), alpha.Token()) == "RUNNER-RELAY/1 pong\n");
            CHECK(ping(beta.Port(), beta.Token()) == "RUNNER-RELAY/1 pong\n");
            CHECK(ping(alpha.Port(), beta.Token()).empty());
            // Stopping one prefix's relay leaves the other prefix's entry in place.
            CHECK(alpha.Stop()); CHECK(GetFileAttributesW(alphaFile.c_str()) == INVALID_FILE_ATTRIBUTES);
            CHECK(GetFileAttributesW(betaFile.c_str()) != INVALID_FILE_ATTRIBUTES && readEntry(betaFile) == betaJson);
            // The same prefix maps to the same scope again (a restarted game replaces its own name).
            CHECK(SetEnvironmentVariableW(L"WINEPREFIX", L"/synthetic/prefix-alpha"));
            TcpRelay again; CHECK(again.Start()); CHECK(again.RegistryFile() == alphaFile);
            CHECK(again.Stop()); CHECK(beta.Stop());
            CHECK(GetFileAttributesW(alphaFile.c_str()) == INVALID_FILE_ATTRIBUTES && GetFileAttributesW(betaFile.c_str()) == INVALID_FILE_ATTRIBUTES);
            CHECK(SetEnvironmentVariableW(L"WINEPREFIX", savedLength ? saved : nullptr));
        }
        CHECK(editor.Stop());
        puts("SYNTHETIC Wine relay tests passed: token, channel, single request line, registry lifetime, same Wine PID in separate prefixes");
    }
    puts("SYNTHETIC inspector transport tests passed: fragmented/invalid/oversized frames, expiry, single-flight, recovery, cancellation, mutate channel outcomes, live channel 64 KiB body and slow compile");
}
