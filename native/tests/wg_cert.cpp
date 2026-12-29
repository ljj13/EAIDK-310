#include "gateway.hpp"
#include <csignal>
#include <iostream>

int main(int argc,char **argv) {
    if (argc!=6) return 2;
    std::signal(SIGPIPE,SIG_IGN);
    eaidk::gateway::Certificate cert{argv[1],argv[2],argv[3],argv[4],std::string_view(argv[5])=="board"};
    return cert.status(std::cout);
}
