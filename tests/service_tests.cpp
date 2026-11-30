// Invokes the real handler, SQLite and files. Does not replace HTTP/browser tests.
#include "../src/app.hpp"
#include <fstream>
#include <iostream>
#include <future>
#include <functional>
#include <memory>
using namespace fd;
void require(bool ok,const std::string& text){if(!ok)throw std::runtime_error(text);}
struct Client{
    App* app;std::string cookie;
    explicit Client(App* a):app(a){}
    Response call(const std::string& method,const std::string& path,Json data={},std::map<std::string,std::string> headers={},std::string raw=""){
        Request r;r.method=method;auto q=path.find('?');r.path=path.substr(0,q);if(q!=std::string::npos)r.query=path.substr(q+1);
        r.headers=std::move(headers);if(!r.headers.count("host"))r.headers["host"]="127.0.0.1:8787";if(!cookie.empty())r.headers["cookie"]=cookie;
        if(!std::holds_alternative<std::nullptr_t>(data.value)){r.body=data.dump();r.headers["content-type"]="application/json";}else r.body=std::move(raw);
        Response res;try{res=app->handle(r);}catch(const ApiError& e){res=Response(Json::object({{"error",e.what()}}),e.status);}
        auto it=res.headers.find("Set-Cookie");if(it!=res.headers.end())cookie=it->second.substr(0,it->second.find(';'));return res;
    }
};
Json body(const Response& r){return Json::parse(r.body);}
std::string contents(Response r){
    require(!r.file.empty(),"Expected file response");HANDLE h=static_cast<HANDLE>(r.file_handle.get());LARGE_INTEGER pos{};pos.QuadPart=r.file_offset;
    require(SetFilePointerEx(h,pos,nullptr,FILE_BEGIN)!=FALSE,"Seek failed");std::string out(size_t(r.file_length),'\0');DWORD read=0;
    if(!out.empty())require(ReadFile(h,out.data(),DWORD(out.size()),&read,nullptr)&&read==out.size(),"Read failed");return out;
}
int wmain(int argc,wchar_t** argv){
    if(argc!=2){std::cerr<<"Usage: service_tests WEB_DIRECTORY\n";return 2;}
    auto root=fs::absolute(L"service-test-data-"+std::to_wstring(GetCurrentProcessId())+L"-"+fs::u8path(random_hex(4)).wstring());
    require(root.parent_path()==fs::current_path()&&!fs::exists(root),"Unsafe test path");
    struct Cleanup{fs::path root;~Cleanup(){std::error_code ec;fs::remove_all(root,ec);}} cleanup{root};
    Config config{root,fs::absolute(argv[1]),8787};auto service=std::make_unique<App>(config);Client alice(service.get()),bob(service.get()),guest(service.get());
    auto account=[](const char* name){return Json::object({{"username",name},{"password","test-password-123"}});};
    require(alice.call("POST","/api/register",account("alice")).status==201,"Registration failed");
    require(bob.call("POST","/api/register",account("bob")).status==201,"Registration failed");
    auto init=[&](Client& c,const std::string& content,const std::string& name="",const std::string& expected=""){
        auto r=c.call("POST","/api/uploads",Json::object({{"name",name.empty()?"file-"+random_hex(4):name},{"size",int64_t(content.size())},{"sha256",expected.empty()?sha256(content):expected}}));
        require(r.status==200||r.status==201,"Init failed: "+r.body);return body(r);
    };
    auto chunk=[&](Client& c,const Json& u,const std::string& data,int64_t offset=0,const std::string& digest=""){
        return c.call("PUT","/api/uploads/"+u.at("id").str(),{},{{"upload-offset",std::to_string(offset)},{"x-chunk-sha256",digest.empty()?sha256(data):digest}},data);
    };
    auto complete=[&](Client& c,const Json& u){return c.call("POST","/api/uploads/"+u.at("id").str()+"/complete");};
    auto upload=[&](Client& c,const std::string& data,const std::string& name=""){
        auto u=init(c,data,name);if(!data.empty())require(chunk(c,u,data).status==200,"Chunk failed");auto r=complete(c,u);require(r.status==201,"Finalize failed: "+r.body);return body(r);
    };
    auto restart=[&]{service.reset();service=std::make_unique<App>(config);alice.app=bob.app=guest.app=service.get();};
    int passed=0,total=0;
    auto test=[&](const char* name,const std::function<void()>& fn){++total;try{fn();++passed;std::cout<<"PASS "<<name<<"\n";}catch(const std::exception& e){std::cout<<"FAIL "<<name<<": "<<e.what()<<"\n";}};
    test("authentication and logout invalidation",[&]{
        require(guest.call("GET","/api/files").status==401,"Unauthorized data exposed");Client c(service.get());
        require(c.call("POST","/api/login",Json::object({{"username","alice"},{"password","wrong-password"}})).status==401,"Bad password accepted");
        auto r=c.call("POST","/api/login",account("alice"));require(r.status==200,"Login failed");require(r.headers["Set-Cookie"].find("HttpOnly")!=std::string::npos,"Cookie protection missing");
        auto old=c.cookie;require(c.call("POST","/api/logout").status==200,"Logout failed");c.cookie=old;require(c.call("GET","/api/me").status==401,"Revoked session accepted");
    });
    test("unique usernames",[&]{require(guest.call("POST","/api/register",account("alice")).status==409,"Duplicate accepted");});
    test("independent cryptographic reference vectors",[&]{
        require(sha256("")=="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","Empty SHA mismatch");
        require(sha256("abc")=="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","SHA mismatch");
        require(password_hash("test-password-123",std::string(32,'0'))=="efddffb3b967e63bd75b01a86c54fa7be97c44cd0f4f0b625643f16351a0025b","PBKDF2 differs from Python hashlib");
    });
    test("Unicode metadata and binary round trip",[&]{
        auto data=std::string("中文内容")+std::string("\0\xff",2);auto f=upload(alice,data,"实验报告 📚.txt");require(f.at("name").str()=="实验报告 📚.txt","Name changed");
        auto r=alice.call("GET","/api/files/"+f.at("id").str()+"/download");require(r.status==200&&contents(r)==data,"Download mismatch");require(r.headers["X-Content-SHA256"]==sha256(data),"Hash header mismatch");
    });
    test("resumption and idempotent replay",[&]{
        auto u=init(alice,"firstSECOND","resume.bin");require(chunk(alice,u,"first").status==200,"Write failed");
        auto r=chunk(alice,u,"first");require(r.status==200&&body(r).at("offset").integer()==5,"Replay duplicated bytes");
        require(chunk(alice,u,"wrong").status==409,"Conflicting retry accepted");require(complete(alice,u).status==409,"Incomplete finalized");
        auto again=init(alice,"firstSECOND","resume.bin");require(again.at("id").str()==u.at("id").str()&&again.at("offset").integer()==5,"Resume lost");
        require(chunk(alice,u,"SECOND",5).status==200,"Resume write failed");require(complete(alice,u).status==201,"Finalize failed");require(complete(alice,u).status==200,"Finalize not idempotent");
    });
    test("bad chunk does not advance progress",[&]{
        auto u=init(alice,"valid");require(chunk(alice,u,"valid",0,std::string(64,'0')).status==422,"Bad hash accepted");
        require(body(alice.call("GET","/api/uploads/"+u.at("id").str())).at("offset").integer()==0,"Progress advanced");
        require(chunk(alice,u,"valid").status==200&&complete(alice,u).status==201,"Correct retry failed");
    });
    test("whole file mismatch and cancellation",[&]{
        auto u=init(alice,"wrong","",sha256("right"));require(chunk(alice,u,"wrong").status==200,"Write failed");require(complete(alice,u).status==422,"Mismatch accepted");
        require(alice.call("DELETE","/api/uploads/"+u.at("id").str()).status==200,"Cancel failed");require(!fs::exists(root/"uploads"/(u.at("id").str()+".part")),"Partial leaked");
    });
    test("ownership guards all file operations",[&]{
        auto f=upload(alice,"private");auto p="/api/files/"+f.at("id").str();require(bob.call("GET",p+"/download").status==404,"Cross-user download");require(bob.call("DELETE",p).status==404,"Cross-user deletion");
        require(bob.call("PATCH",p,Json::object({{"name","stolen"}})).status==404,"Cross-user rename");require(bob.call("POST",p+"/shares",Json::object({{"hours",1}})).status==404,"Cross-user sharing");
        require(bob.call("GET","/api/uploads/"+f.at("id").str()).status==404,"Cross-user upload read");
    });
    test("sharing and revocation",[&]{
        auto f=upload(alice,"shared");auto r=alice.call("POST","/api/files/"+f.at("id").str()+"/shares",Json::object({{"hours",1}}));require(r.status==201,"Share failed");
        auto s=body(r);auto p="/api/shared/"+s.at("url").str().substr(3);require(guest.call("GET",p).status==200&&contents(guest.call("GET",p+"/download"))=="shared","Shared download failed");
        require(bob.call("DELETE","/api/shares/"+s.at("id").str()).status==404,"Cross-user revoke");require(alice.call("DELETE","/api/shares/"+s.at("id").str()).status==200,"Revoke failed");require(guest.call("GET",p).status==404,"Revoked link active");
    });
    test("expired tokens",[&]{
        auto f=upload(alice,"expired");auto s=body(alice.call("POST","/api/files/"+f.at("id").str()+"/shares",Json::object({{"hours",1}})));
        Db db(root/"filedock.sqlite3");db.execute("UPDATE shares SET expires_at=0 WHERE id=?",{s.at("id")});require(guest.call("GET","/api/shared/"+s.at("url").str().substr(3)).status==404,"Expired link active");
    });
    test("single suffix and invalid ranges",[&]{
        auto f=upload(alice,"0123456789");auto p="/api/files/"+f.at("id").str()+"/download";auto r=alice.call("GET",p,{},{{"range","bytes=2-5"}});
        require(r.status==206&&contents(r)=="2345"&&r.headers["Content-Range"]=="bytes 2-5/10","Range mismatch");
        require(contents(alice.call("GET",p,{},{{"range","bytes=-3"}}))=="789","Suffix mismatch");
        require(alice.call("GET",p,{},{{"range","bytes=99-"}}).status==416,"Invalid range accepted");require(alice.call("GET",p,{},{{"range","bytes=1-2,4-5"}}).status==416,"Multirange accepted");
    });
    test("empty files",[&]{auto f=upload(alice,"");require(contents(alice.call("GET","/api/files/"+f.at("id").str()+"/download")).empty(),"Empty file failed");});
    test("rename search and cascading deletion",[&]{
        auto f=upload(alice,"manage");auto p="/api/files/"+f.at("id").str(),marker="marker-"+random_hex(6)+".txt";require(alice.call("PATCH",p,Json::object({{"name",marker}})).status==200,"Rename failed");
        auto found=body(alice.call("GET","/api/files?q="+marker));require(std::get<Json::Array>(found.at("files").value).size()==1,"Search failed");auto s=body(alice.call("POST",p+"/shares",Json::object({{"hours",24}})));
        require(alice.call("DELETE",p).status==200&&fs::exists(root/"blobs"/f.at("id").str()),"Trash failed or removed recoverable bytes");require(guest.call("GET","/api/shared/"+s.at("url").str().substr(3)).status==404,"Share not cascaded");
    });
    test("path size and type validation",[&]{
        for(auto name:{"../escape","bad\\name","bad\r\nname",""})require(alice.call("POST","/api/uploads",Json::object({{"name",name},{"size",1},{"sha256",std::string(64,'a')}})).status==400,"Unsafe name accepted");
        require(alice.call("POST","/api/uploads",Json::object({{"name","safe"},{"size",true},{"sha256",std::string(64,'a')}})).status==400,"Boolean size accepted");
        require(alice.call("POST","/api/uploads",Json::object({{"name","safe"},{"size",int64_t(536870913)},{"sha256",std::string(64,'a')}})).status==413,"Oversize accepted");
    });
    test("quota includes pending reservations",[&]{
        std::vector<std::string> ids;
        for(int i=0;i<4;++i){auto r=bob.call("POST","/api/uploads",Json::object({{"name","reserve-"+std::to_string(i)},{"size",MAX_FILE_BYTES},{"sha256",std::string(64,'a')}}));require(r.status==201,"Reserve failed");ids.push_back(body(r).at("id").str());}
        require(bob.call("POST","/api/uploads",Json::object({{"name","overflow"},{"size",1},{"sha256",std::string(64,'a')}})).status==409,"Quota overflow");
        for(auto& id:ids)require(bob.call("DELETE","/api/uploads/"+id).status==200,"Cancellation failed");
    });
    test("parallel replay is serialized",[&]{
        auto u=init(alice,"parallel");std::vector<std::future<int>> requests;for(int i=0;i<6;++i)requests.push_back(std::async(std::launch::async,[&]{return chunk(alice,u,"parallel").status;}));
        for(auto& f:requests)require(f.get()==200,"Parallel request failed");require(body(alice.call("GET","/api/uploads/"+u.at("id").str())).at("offset").integer()==8,"Duplicated bytes");require(complete(alice,u).status==201,"Cannot finalize");
    });
    test("restart and uncommitted tail recovery",[&]{
        auto u=init(alice,"firstSECOND","restart.bin");require(chunk(alice,u,"first").status==200,"Write failed");
        {std::ofstream f(root/"uploads"/(u.at("id").str()+".part"),std::ios::app|std::ios::binary);f<<"uncommitted-tail";}
        restart();require(alice.call("GET","/api/me").status==200,"Session lost");require(chunk(alice,u,"SECOND",5).status==200&&complete(alice,u).status==201,"Recovery failed");
        require(contents(alice.call("GET","/api/files/"+u.at("id").str()+"/download"))=="firstSECOND","Recovered bytes differ");
    });
    test("rename before commit recovery",[&]{
        auto u=init(alice,"recovery","recover.bin");require(chunk(alice,u,"recovery").status==200,"Write failed");
        fs::rename(root/"uploads"/(u.at("id").str()+".part"),root/"blobs"/u.at("id").str());restart();require(complete(alice,u).status==201,"Finalize recovery failed");
    });
    test("origin host and static route guards",[&]{
        require(alice.call("POST","/api/uploads",Json::object({}),{{"origin","https://example.com"}}).status==403,"Origin guard failed");require(guest.call("GET","/api/health",{},{{"host","evil.invalid"}}).status==403,"Host guard failed");
        require(guest.call("GET","/../data/filedock.sqlite3").status==401,"Traversal exposed");require(guest.call("GET","/").body.find("<!doctype html>")!=std::string::npos,"UI missing");
    });
    test("malformed and ambiguous JSON",[&]{
        for(auto raw:{"{\"username\":\"alice\",\"username\":\"bob\"}","{\"username\":\"\\ud800\"}","{\"size\":1.5}","{\"a\":01}"})require(guest.call("POST","/api/login",{},{{"content-type","application/json"}},raw).status==400,"Malformed JSON accepted");
        require(guest.call("POST","/api/login",{},{{"content-type","application/jsonInvalid"}},"{}").status==400,"Media type accepted");
    });
    test("stored secrets",[&]{
        Db db(root/"filedock.sqlite3");auto token=alice.cookie.substr(9);require(db.query("SELECT 1 FROM sessions WHERE token_hash=?",{token}).empty(),"Raw token stored");require(!db.query("SELECT 1 FROM sessions WHERE token_hash=?",{sha256(token)}).empty(),"Token hash missing");
    });
    test("owner rotates sharing link without extending expiry",[&]{
        auto f=upload(alice,"rotating-share");
        auto shared=body(alice.call("POST","/api/files/"+f.at("id").str()+"/shares",Json::object({{"hours",1}})));
        auto path="/api/shares/"+shared.at("id").str()+"/rotate";
        require(bob.call("POST",path).status==404,"Another account rotated a share");
        require(guest.call("POST",path).status==401,"Anonymous rotation accepted");
        auto response=alice.call("POST",path);
        require(response.status==200,"Rotation failed");
        auto changed=body(response);
        require(changed.at("expires_at").integer()==shared.at("expires_at").integer(),"Rotation extended expiry");
        require(guest.call("GET","/api/shared/"+shared.at("url").str().substr(3)).status==404,"Old link remained active");
        require(contents(guest.call("GET","/api/shared/"+changed.at("url").str().substr(3)+"/download"))=="rotating-share","New link failed");
        Db db(root/"filedock.sqlite3");db.execute("UPDATE shares SET expires_at=0 WHERE id=?",{shared.at("id")});
        require(alice.call("POST",path).status==404,"Expired share revived");
    });
    auto expect_failure = [&](const std::function<void()>& action) {
        bool failed = false;
        try { action(); } catch (const std::exception&) { failed = true; }
        require(failed, "Injected storage failure was not surfaced");
    };
    struct TriggerCleanup {
        Db& db; std::string name;
        ~TriggerCleanup() { try { db.execute("DROP TRIGGER IF EXISTS " + name); } catch (...) {} }
    };
    test("registration rolls back user if session storage fails",[&]{
        Db db(root/"filedock.sqlite3");
        auto sessions=db.query("SELECT COUNT(*) AS n FROM sessions")[0].at("n").integer();
        {
            TriggerCleanup cleanup{db,"fail_session"};
            db.execute("CREATE TRIGGER fail_session BEFORE INSERT ON sessions BEGIN SELECT RAISE(ABORT,'injected session failure'); END");
            Client candidate(service.get());
            expect_failure([&]{candidate.call("POST","/api/register",account("rollback_user"));});
            require(db.query("SELECT id FROM users WHERE username='rollback_user'").empty(),"Half-created account remained");
            require(db.query("SELECT COUNT(*) AS n FROM sessions")[0].at("n").integer()==sessions,"Session leaked");
        }
        Client candidate(service.get());
        require(candidate.call("POST","/api/register",account("rollback_user")).status==201,"Retry could not create account");
    });
    test("login rolls back session if audit storage fails",[&]{
        Db db(root/"filedock.sqlite3");
        auto before=db.query("SELECT COUNT(*) AS n FROM sessions")[0].at("n").integer();
        TriggerCleanup cleanup{db,"fail_login_audit"};
        db.execute("CREATE TRIGGER fail_login_audit BEFORE INSERT ON audit WHEN NEW.action='login' BEGIN SELECT RAISE(ABORT,'injected audit failure'); END");
        Client candidate(service.get());expect_failure([&]{candidate.call("POST","/api/login",account("alice"));});
        require(db.query("SELECT COUNT(*) AS n FROM sessions")[0].at("n").integer()==before,"Unreported session committed");
        require(alice.call("GET","/api/me").status==200,"Existing session damaged");
    });
    test("chunk commit failure preserves progress and retry bytes",[&]{
        auto u=init(alice,"retry-after-db-failure");auto id=u.at("id").str();Db db(root/"filedock.sqlite3");
        {
            TriggerCleanup cleanup{db,"fail_offset"};
            db.execute("CREATE TRIGGER fail_offset BEFORE UPDATE OF offset ON uploads WHEN NEW.id='"+id+"' BEGIN SELECT RAISE(ABORT,'injected progress failure'); END");
            expect_failure([&]{chunk(alice,u,"retry-after-db-failure");});
            require(body(alice.call("GET","/api/uploads/"+id)).at("offset").integer()==0,"Failed commit advanced progress");
            require(complete(alice,u).status==409,"Uncommitted bytes archived");
        }
        require(chunk(alice,u,"retry-after-db-failure").status==200&&complete(alice,u).status==201,"Retry did not recover");
        require(contents(alice.call("GET","/api/files/"+id+"/download"))=="retry-after-db-failure","Retry duplicated bytes");
    });
    test("finalization database failure survives service restart",[&]{
        auto u=init(alice,"recover-final-commit");auto id=u.at("id").str();require(chunk(alice,u,"recover-final-commit").status==200,"Chunk failed");Db db(root/"filedock.sqlite3");
        {
            TriggerCleanup cleanup{db,"fail_archive"};
            db.execute("CREATE TRIGGER fail_archive BEFORE INSERT ON files WHEN NEW.id='"+id+"' BEGIN SELECT RAISE(ABORT,'injected archive failure'); END");
            expect_failure([&]{complete(alice,u);});
            require(db.query("SELECT id FROM files WHERE id=?",{id}).empty(),"Failed archive committed");
            require(body(alice.call("GET","/api/uploads/"+id)).at("completed").integer()==0,"False completion recorded");
            require(fs::exists(root/"blobs"/id),"Recovery blob lost");
        }
        restart();require(complete(alice,u).status==201,"Restart did not recover archive");
        require(contents(alice.call("GET","/api/files/"+id+"/download"))=="recover-final-commit","Recovered bytes differ");
    });
    test("locked upload file fails without advancing offset",[&]{
        auto u=init(alice,"file-locked");auto id=u.at("id").str();
        {
            HANDLE h=CreateFileW((root/"uploads"/(id+".part")).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            require(h!=INVALID_HANDLE_VALUE,"Cannot create real sharing restriction");
            auto owner=std::shared_ptr<void>(h,[](void* handle){CloseHandle(static_cast<HANDLE>(handle));});
            expect_failure([&]{chunk(alice,u,"file-locked");});
            require(body(alice.call("GET","/api/uploads/"+id)).at("offset").integer()==0,"Locked file advanced offset");
        }
        require(chunk(alice,u,"file-locked").status==200&&complete(alice,u).status==201,"Upload did not recover after unlocking");
    });
    test("truncated and missing partials cannot falsely complete",[&]{
        auto u=init(alice,"firstSECOND");auto id=u.at("id").str();
        require(chunk(alice,u,"first").status==200,"Chunk failed");
        fs::resize_file(root/"uploads"/(id+".part"),2);
        require(chunk(alice,u,"SECOND",5).status==409,"Truncated prefix accepted");
        require(body(alice.call("GET","/api/uploads/"+id)).at("offset").integer()==5,"Damaged upload offset changed");
        fs::remove(root/"uploads"/(id+".part"));
        require(chunk(alice,u,"SECOND",5).status==409&&complete(alice,u).status==409,"Missing data completed");
        require(alice.call("DELETE","/api/uploads/"+id).status==200,"Damaged upload could not be cancelled");
    });
    test("stale tab account binding rejects reads mutations and logout",[&]{
        auto alice_id=body(alice.call("GET","/api/me")).at("user").at("id").integer();
        auto bob_id=body(bob.call("GET","/api/me")).at("user").at("id").integer();
        std::map<std::string,std::string> stale{{"x-filedock-user",std::to_string(alice_id)}};
        auto before=body(bob.call("GET","/api/uploads")).at("uploads").dump();
        require(bob.call("GET","/api/files",{},stale).status==401,"Stale tab read another account");
        require(bob.call("POST","/api/uploads",Json::object({{"name","wrong-account"},{"size",0},{"sha256",sha256("")}}),stale).status==401,"Stale tab created a task");
        require(bob.call("POST","/api/logout",{},stale).status==401,"Stale tab logged out the new account");
        require(body(bob.call("GET","/api/uploads")).at("uploads").dump()==before,"Wrong-account request changed tasks");
        require(bob.call("GET","/api/me",{},{{"x-filedock-user",std::to_string(bob_id)}}).status==200,"Matching account rejected");
    });
    test("parallel finalization archives exactly once",[&]{
        auto u=init(alice,"concurrent-complete");auto id=u.at("id").str();require(chunk(alice,u,"concurrent-complete").status==200,"Chunk failed");
        std::vector<std::future<int>> requests;
        for(int i=0;i<6;++i)requests.push_back(std::async(std::launch::async,[&]{return complete(alice,u).status;}));
        int created=0;for(auto& f:requests){auto status=f.get();require(status==200||status==201,"Concurrent complete failed");if(status==201)++created;}
        require(created==1,"Archive was created more than once");
        Db db(root/"filedock.sqlite3");require(db.query("SELECT COUNT(*) AS n FROM files WHERE id=?",{id})[0].at("n").integer()==1,"Duplicate archive metadata");
        require(contents(alice.call("GET","/api/files/"+id+"/download"))=="concurrent-complete","Concurrent completion changed bytes");
    });
    test("unfinished task limit includes zero byte files",[&]{
        std::vector<std::string> ids;
        for(int i=0;i<32;++i)ids.push_back(init(bob,"","empty-reservation-"+std::to_string(i)).at("id").str());
        require(bob.call("POST","/api/uploads",Json::object({{"name","one-more-empty"},{"size",0},{"sha256",sha256("")}})).status==409,"Zero-byte tasks bypassed limit");
        for(auto& id:ids)require(bob.call("DELETE","/api/uploads/"+id).status==200,"Cannot release task slot");
    });
    test("concurrent reservations cannot oversubscribe quota",[&]{
        std::vector<std::string> ids;
        for(int i=0;i<3;++i){
            auto r=bob.call("POST","/api/uploads",Json::object({{"name","concurrent-reserve-base-"+std::to_string(i)},{"size",MAX_FILE_BYTES},{"sha256",std::string(64,'a')}}));
            require(r.status==201,"Base reservation failed");ids.push_back(body(r).at("id").str());
        }
        std::vector<std::future<Response>> requests;
        for(int i=0;i<8;++i)requests.push_back(std::async(std::launch::async,[&,i]{
            return bob.call("POST","/api/uploads",Json::object({{"name","concurrent-last-slot-"+std::to_string(i)},{"size",MAX_FILE_BYTES},{"sha256",std::string(64,'a')}}));
        }));
        int accepted=0;for(auto& f:requests){auto r=f.get();require(r.status==201||r.status==409,"Reservation request failed");if(r.status==201){++accepted;ids.push_back(body(r).at("id").str());}}
        require(accepted==1,"Concurrent requests oversubscribed quota");
        for(auto& id:ids)require(bob.call("DELETE","/api/uploads/"+id).status==200,"Cannot release reservation");
    });
    test("trash restore preserves bytes quota and invalidates old shares",[&]{
        auto f=upload(alice,"recoverable-data","trash-lifecycle.txt");auto id=f.at("id").str();
        auto before=body(alice.call("GET","/api/stats"));
        auto shared=body(alice.call("POST","/api/files/"+id+"/shares",Json::object({{"hours",1}})));
        auto public_path="/api/shared/"+shared.at("url").str().substr(3);
        require(alice.call("DELETE","/api/files/"+id).status==200,"Trash failed");
        require(alice.call("DELETE","/api/files/"+id).status==200,"Repeated trash is not idempotent");
        auto stats=body(alice.call("GET","/api/stats"));
        require(stats.at("used_bytes").integer()==before.at("used_bytes").integer(),"Trash falsely released quota");
        require(stats.at("files").integer()==before.at("files").integer()-1,"Trashed file counted as active");
        require(stats.at("trash_bytes").integer()==before.at("trash_bytes").integer()+f.at("size").integer(),"Trash size not counted");
        require(alice.call("GET","/api/files/"+id+"/download").status==404,"Trashed file directly downloadable");
        require(alice.call("PATCH","/api/files/"+id,Json::object({{"name","renamed"}})).status==404,"Trashed file renamed");
        require(alice.call("POST","/api/files/"+id+"/shares",Json::object({{"hours",1}})).status==404,"Trashed file shared");
        require(guest.call("GET",public_path+"/download").status==404,"Trash left old link active");
        require(alice.call("POST","/api/trash/"+id+"/restore").status==200,"Restore failed");
        require(alice.call("POST","/api/trash/"+id+"/restore").status==200,"Repeated restore failed");
        require(contents(alice.call("GET","/api/files/"+id+"/download"))=="recoverable-data","Restored bytes differ");
        require(guest.call("GET",public_path).status==404,"Restore revived an old sharing link");
    });
    test("trash routes enforce ownership and protect active files",[&]{
        auto f=upload(alice,"trash-private");auto id=f.at("id").str(),path="/api/trash/"+id;
        require(alice.call("DELETE",path).status==409,"Active file was permanently deleted");
        require(alice.call("DELETE","/api/files/"+id).status==200,"Trash failed");
        require(bob.call("POST",path+"/restore").status==404&&bob.call("DELETE",path).status==404,"Cross-account trash mutation");
        require(guest.call("POST",path+"/restore").status==401,"Anonymous restore accepted");
        auto list=body(bob.call("GET","/api/trash")).at("files").dump();
        require(list.find(id)==std::string::npos,"Another account listed private trash");
    });
    test("permanent deletion releases metadata quota and bytes",[&]{
        auto f=upload(alice,"permanent-trash");auto id=f.at("id").str();
        require(alice.call("DELETE","/api/files/"+id).status==200,"Trash failed");
        auto before=body(alice.call("GET","/api/stats"));
        auto r=alice.call("DELETE","/api/trash/"+id);require(r.status==200,"Purge failed");
        require(!fs::exists(root/"blobs"/id),"Purge left recoverable bytes");
        require(body(alice.call("GET","/api/stats")).at("used_bytes").integer()==before.at("used_bytes").integer()-f.at("size").integer(),"Purge did not release logical quota");
        require(alice.call("POST","/api/trash/"+id+"/restore").status==404,"Purged file restored");
        Db db(root/"filedock.sqlite3");require(db.query("SELECT id FROM uploads WHERE id=?",{id}).empty(),"Completed upload metadata leaked");
    });
    test("permanent deletion denied by file lock keeps recovery possible",[&]{
        auto f=upload(alice,"locked-purge");auto id=f.at("id").str();alice.call("DELETE","/api/files/"+id);
        {
            HANDLE h=CreateFileW((root/"blobs"/id).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            require(h!=INVALID_HANDLE_VALUE,"Could not lock blob");
            auto owner=std::shared_ptr<void>(h,[](void* handle){CloseHandle(static_cast<HANDLE>(handle));});
            require(alice.call("DELETE","/api/trash/"+id).status==409,"Locked blob purge claimed success");
            require(fs::exists(root/"blobs"/id),"Locked blob lost");
        }
        require(alice.call("POST","/api/trash/"+id+"/restore").status==200,"Locked purge destroyed recovery state");
    });
    test("trash restore and purge rollback on database failures",[&]{
        auto f=upload(alice,"transactional-trash");auto id=f.at("id").str();Db db(root/"filedock.sqlite3");
        auto share=body(alice.call("POST","/api/files/"+id+"/shares",Json::object({{"hours",1}})));
        auto public_path="/api/shared/"+share.at("url").str().substr(3);
        {
            TriggerCleanup cleanup{db,"fail_trash_audit"};
            db.execute("CREATE TRIGGER fail_trash_audit BEFORE INSERT ON audit WHEN NEW.action='trash' BEGIN SELECT RAISE(ABORT,'injected trash failure'); END");
            expect_failure([&]{alice.call("DELETE","/api/files/"+id);});
            require(alice.call("GET","/api/files/"+id+"/download").status==200&&guest.call("GET",public_path).status==200,"Trash rollback lost data or sharing");
        }
        alice.call("DELETE","/api/files/"+id);
        {
            TriggerCleanup cleanup{db,"fail_restore_audit"};
            db.execute("CREATE TRIGGER fail_restore_audit BEFORE INSERT ON audit WHEN NEW.action='restore' BEGIN SELECT RAISE(ABORT,'injected restore failure'); END");
            expect_failure([&]{alice.call("POST","/api/trash/"+id+"/restore");});
            require(alice.call("GET","/api/files/"+id+"/download").status==404,"Failed restore became active");
        }
        {
            TriggerCleanup cleanup{db,"fail_purge_audit"};
            db.execute("CREATE TRIGGER fail_purge_audit BEFORE INSERT ON audit WHEN NEW.action='purge' BEGIN SELECT RAISE(ABORT,'injected purge failure'); END");
            expect_failure([&]{alice.call("DELETE","/api/trash/"+id);});
            require(fs::exists(root/"blobs"/id),"DB rollback occurred after irreversible blob deletion");
        }
        require(alice.call("POST","/api/trash/"+id+"/restore").status==200,"Purge rollback did not preserve recovery");
    });
    test("damaged trash cannot be restored but can be cleared",[&]{
        auto f=upload(alice,"good");auto id=f.at("id").str();alice.call("DELETE","/api/files/"+id);
        {std::ofstream file(root/"blobs"/id,std::ios::binary|std::ios::trunc);file<<"evil";}
        require(alice.call("POST","/api/trash/"+id+"/restore").status==422,"Corrupted blob restored");
        fs::remove(root/"blobs"/id);
        require(alice.call("POST","/api/trash/"+id+"/restore").status==409,"Missing blob restored");
        require(alice.call("DELETE","/api/trash/"+id).status==200,"Missing blob metadata could not be cleared");
    });
    test("restart preserves trash and restore data",[&]{
        auto f=upload(alice,"trash-survives-restart");auto id=f.at("id").str();alice.call("DELETE","/api/files/"+id);
        restart();require(fs::exists(root/"blobs"/id),"Startup cleanup removed trashed data");
        require(body(alice.call("GET","/api/trash")).at("files").dump().find(id)!=std::string::npos,"Trash metadata lost on restart");
        require(alice.call("POST","/api/trash/"+id+"/restore").status==200,"Restore after restart failed");
        require(contents(alice.call("GET","/api/files/"+id+"/download"))=="trash-survives-restart","Restart changed trashed bytes");
    });
    test("parallel restore and purge preserve one consistent outcome",[&]{
        auto f=upload(alice,"restore-purge-race");auto id=f.at("id").str();alice.call("DELETE","/api/files/"+id);
        std::promise<void> start;auto gate=start.get_future().share();
        auto restore=std::async(std::launch::async,[&]{gate.wait();return alice.call("POST","/api/trash/"+id+"/restore").status;});
        auto purge=std::async(std::launch::async,[&]{gate.wait();return alice.call("DELETE","/api/trash/"+id).status;});
        start.set_value();auto r=restore.get(),p=purge.get();
        require((r==200&&p==409)||(r==404&&p==200),"Restore/purge race gave inconsistent statuses");
        if(r==200)require(contents(alice.call("GET","/api/files/"+id+"/download"))=="restore-purge-race","Winning restore lost bytes");
        else require(!fs::exists(root/"blobs"/id),"Winning purge kept recoverable bytes");
    });
    test("trash consumes quota until permanent deletion",[&]{
        Client c(service.get());require(c.call("POST","/api/register",account("trashquota")).status==201,"Quota account setup failed");
        auto f=upload(c,"x");auto id=f.at("id").str();c.call("DELETE","/api/files/"+id);
        std::vector<std::string> ids;
        for(int i=0;i<3;++i){
            auto r=c.call("POST","/api/uploads",Json::object({{"name","trash-reserve-"+std::to_string(i)},{"size",MAX_FILE_BYTES},{"sha256",std::string(64,'a')}}));
            require(r.status==201,"Base reservation failed");ids.push_back(body(r).at("id").str());
        }
        require(c.call("POST","/api/uploads",Json::object({{"name","too-much"},{"size",MAX_FILE_BYTES},{"sha256",std::string(64,'a')}})).status==409,"Trash bypassed quota");
        auto r=c.call("POST","/api/uploads",Json::object({{"name","last-space"},{"size",MAX_FILE_BYTES-1},{"sha256",std::string(64,'a')}}));
        require(r.status==201,"Exact remaining reservation failed");ids.push_back(body(r).at("id").str());
        require(c.call("POST","/api/trash/"+id+"/restore").status==200,"Restore incorrectly needed extra quota");
        c.call("DELETE","/api/files/"+id);require(c.call("DELETE","/api/trash/"+id).status==200,"Purge failed");
        r=c.call("POST","/api/uploads",Json::object({{"name","released-byte"},{"size",1},{"sha256",std::string(64,'a')}}));
        require(r.status==201,"Purge did not release byte");ids.push_back(body(r).at("id").str());
        for(auto& pending:ids)c.call("DELETE","/api/uploads/"+pending);
    });
    test("legacy schema migration preserves files and login sessions",[&]{
        auto legacy=root/"legacy-data";fs::create_directories(legacy/"blobs");auto id=random_hex(16),token=random_hex(32),data=std::string("legacy-bytes");
        {std::ofstream file(legacy/"blobs"/id,std::ios::binary);file<<data;}
        {
            Db db(legacy/"filedock.sqlite3");
            db.execute("CREATE TABLE users(id INTEGER PRIMARY KEY,username TEXT NOT NULL UNIQUE,salt TEXT NOT NULL,password_hash TEXT NOT NULL,created_at INTEGER NOT NULL)");
            db.execute("CREATE TABLE files(id TEXT PRIMARY KEY,user_id INTEGER NOT NULL REFERENCES users(id),name TEXT NOT NULL,size INTEGER NOT NULL CHECK(size>=0),sha256 TEXT NOT NULL,created_at INTEGER NOT NULL)");
            db.execute("CREATE TABLE sessions(token_hash TEXT PRIMARY KEY,user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,expires_at INTEGER NOT NULL)");
            db.execute("INSERT INTO users VALUES(1,'legacy','salt','hash',?)",{now()});
            db.execute("INSERT INTO files VALUES(?,1,'legacy.txt',?,?,?)",{id,int64_t(data.size()),sha256(data),now()});
            db.execute("INSERT INTO sessions VALUES(?,1,?)",{sha256(token),now()+3600});
            db.execute("PRAGMA user_version=1");
        }
        App migrated(Config{legacy,config.web,8787});Client c(&migrated);c.cookie="fd_token="+token;
        require(c.call("GET","/api/me").status==200,"Migration lost session");
        require(contents(c.call("GET","/api/files/"+id+"/download"))==data,"Migration lost bytes");
        require(c.call("DELETE","/api/files/"+id).status==200&&c.call("POST","/api/trash/"+id+"/restore").status==200,"Migrated file cannot use trash");
        Db db(legacy/"filedock.sqlite3");require(db.query("PRAGMA user_version")[0].at("user_version").integer()==2,"Schema version not upgraded");
    });
    test("failed schema migration rolls back and future schema is rejected",[&]{
        auto path=root/"migration-failure.sqlite3";Db db(path);
        db.execute("CREATE TABLE files(id TEXT PRIMARY KEY,user_id INTEGER,name TEXT,size INTEGER,sha256 TEXT,created_at INTEGER)");
        db.execute("CREATE TABLE files_trash_owner(marker TEXT)");
        db.execute("PRAGMA user_version=1");expect_failure([&]{db.initialize();});
        require(db.query("PRAGMA user_version")[0].at("user_version").integer()==1,"Failed migration advanced version");
        for(auto& column:db.query("PRAGMA table_info(files)"))require(column.at("name").str()!="deleted_at","Failed migration left partial schema");
        db.execute("DROP TABLE files_trash_owner");db.initialize();
        db.execute("PRAGMA user_version=3");expect_failure([&]{db.initialize();});
        require(db.query("PRAGMA user_version")[0].at("user_version").integer()==3,"Future schema was downgraded");
    });
    test("authentication rate limiting",[&]{
        int status=0;for(int i=0;i<31&&status!=429;++i)status=guest.call("POST","/api/login",Json::object({{"username","nobody"},{"password","bad-password"}})).status;
        require(status==429,"Rate limit missing");
    });
    service.reset();std::cout<<"RESULT "<<passed<<"/"<<total<<" service scenarios passed\n";return passed==total?0:1;
}
