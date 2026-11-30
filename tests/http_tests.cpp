#include "../src/http.hpp"
#include <chrono>
#include <future>
#include <iostream>
#include <thread>
#include <vector>

using namespace fd;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Socket {
    SOCKET value = INVALID_SOCKET;
    explicit Socket(SOCKET s) : value(s) {}
    Socket(const Socket&) = delete;
    Socket(Socket&& other) noexcept : value(other.value) { other.value = INVALID_SOCKET; }
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};
int free_port() {
    Socket s(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)); require(s.value != INVALID_SOCKET, "Cannot create probe socket");
    sockaddr_in address{}; address.sin_family=AF_INET; address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    require(bind(s.value,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0,"Cannot bind probe socket");
    int length=sizeof(address);require(getsockname(s.value,reinterpret_cast<sockaddr*>(&address),&length)==0,"Cannot discover probe port");
    return ntohs(address.sin_port);
}
struct Harness {
    HttpServer server;
    int port = free_port();
    std::future<bool> run;
    Harness(uint32_t milliseconds, std::function<Response(const Request&)> handler) : server(milliseconds) {
        auto ready=std::make_shared<std::promise<bool>>();auto result=ready->get_future();
        run=std::async(std::launch::async,[&,ready,handler] {
            bool announced=false;
            bool ok=server.listen(port,handler,[&]{announced=true;ready->set_value(true);});
            if(!announced)ready->set_value(false);return ok;
        });
        if(result.wait_for(5s)!=std::future_status::ready){server.stop();run.wait();throw std::runtime_error("Listener startup timed out");}
        require(result.get(),"Listener startup failed");
    }
    ~Harness(){server.stop();if(run.valid())run.wait();}
    Socket connect() {
        Socket s(socket(AF_INET,SOCK_STREAM,IPPROTO_TCP));require(s.value!=INVALID_SOCKET,"Cannot create client socket");
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(u_short(port));address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        require(::connect(s.value,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0,"Cannot connect to local server");
        DWORD timeout=4000;setsockopt(s.value,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));return s;
    }
    std::string host() const { return "Host: 127.0.0.1:"+std::to_string(port)+"\r\n"; }
};
void send_text(Socket& socket,const std::string& text){
    size_t offset=0;while(offset<text.size()){int n=send(socket.value,text.data()+offset,int(text.size()-offset),0);require(n>0,"Cannot send fixture");offset+=n;}
}
std::string response(Socket& socket){
    char buffer[8192];std::string out;int n;
    while((n=recv(socket.value,buffer,sizeof(buffer),0))>0)out.append(buffer,n);
    require(!out.empty(),"No HTTP response");return out;
}
int main(){
    WSADATA data{};require(WSAStartup(MAKEWORD(2,2),&data)==0,"Winsock unavailable");
    struct Cleanup{~Cleanup(){WSACleanup();}} cleanup;
    int passed=0,total=0;
    auto test=[&](const char* name,const std::function<void()>& body){
        ++total;try{body();++passed;std::cout<<"PASS "<<name<<std::endl;}
        catch(const std::exception& e){std::cout<<"FAIL "<<name<<": "<<e.what()<<std::endl;}
    };
    auto ok=[](const Request&){return Response(Json::object({{"ok",true}}));};
    test("trickling headers obey total request deadline",[&]{
        Harness h(1000,ok);auto client=h.connect();auto started=Clock::now();
        send_text(client,"GET / HTTP/1.1\r\n"+h.host()+"X-Slow: ");
        for(int i=0;i<4;++i){std::this_thread::sleep_for(200ms);send_text(client,"a");}
        auto wire=response(client);
        require(wire.find("408 Request Timeout")!=std::string::npos,"Slow header was not timed out");
        require(Clock::now()-started<1550ms,"Each byte reset the deadline");
    });
    test("trickling body obeys total request deadline",[&]{
        Harness h(1000,ok);auto client=h.connect();auto started=Clock::now();
        send_text(client,"POST / HTTP/1.1\r\n"+h.host()+"Content-Length: 20\r\n\r\n");
        for(int i=0;i<4;++i){std::this_thread::sleep_for(200ms);send_text(client,"a");}
        require(response(client).find("408 Request Timeout")!=std::string::npos,"Slow body was not timed out");
        require(Clock::now()-started<1550ms,"Body fragments reset the deadline");
    });
    test("queue wait consumes request deadline",[&]{
        auto release=std::make_shared<std::promise<void>>();auto gate=release->get_future().share();
        std::atomic<int> entered{0};
        // Ensure a failed assertion also releases handlers before joining their threads.
        Harness h(200,[&](const Request&){++entered;gate.wait();return ok(Request{});});
        struct Release{std::shared_ptr<std::promise<void>> p;~Release(){try{p->set_value();}catch(...){}}} unblock{release};
        std::vector<Socket> clients;
        for(int i=0;i<8;++i){clients.push_back(h.connect());send_text(clients.back(),"GET / HTTP/1.1\r\n"+h.host()+"\r\n");}
        auto limit=Clock::now()+3s;while(entered.load()<8&&Clock::now()<limit)std::this_thread::sleep_for(10ms);
        require(entered==8,"Workers did not enter handlers");
        auto queued=h.connect();send_text(queued,"GET / HTTP/1.1\r\n"+h.host()+"\r\n");
        std::this_thread::sleep_for(400ms);release->set_value();
        require(response(queued).find("408 Request Timeout")!=std::string::npos,"Queued request received a fresh budget");
        require(entered==8,"Expired queued request reached handler");
    });
    test("stop interrupts active and queued incomplete connections",[&]{
        std::atomic<int> entered{0};Harness h(15000,[&](const Request&){++entered;return ok(Request{});});
        std::vector<Socket> clients;
        for(int i=0;i<32;++i){clients.push_back(h.connect());send_text(clients.back(),"GET / HTTP/1.1\r\n");}
        std::this_thread::sleep_for(150ms);auto started=Clock::now();h.server.stop();
        require(h.run.wait_for(2500ms)==std::future_status::ready,"Shutdown waited for socket timeouts");
        require(h.run.get(),"Listener failed");
        require(Clock::now()-started<2500ms,"Network shutdown exceeded bound");
        require(entered==0,"Incomplete request reached handler");
    });
    std::cout<<"RESULT "<<passed<<"/"<<total<<" HTTP lifecycle scenarios passed\n";
    return passed==total?0:1;
}
