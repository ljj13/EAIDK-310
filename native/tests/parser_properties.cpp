// Bounded, reproducible grammar fuzzing. All inputs stay in memory.
#include "boot_files.hpp"
#include <array>
#include <cstdio>
#include <random>

namespace {
using namespace eaidk;
using std::string;
using std::string_view;
constexpr unsigned seed=3102026;
unsigned iteration=0;
void require(bool ok,const char *property) {
    if (!ok) {
        std::fprintf(stderr,"seed=%u iteration=%u: %s\n",seed,iteration,property);
        std::exit(1);
    }
}
template<class Error,class F> void rejects(F fn) {
    try { fn(); } catch (const Error &) { return; }
    require(false,"invalid input accepted");
}
std::mt19937 rng(seed);
string word(string_view alphabet,unsigned limit) {
    string result;
    for (auto n=1+rng()%limit;n;--n) result+=alphabet[rng()%alphabet.size()];
    return result;
}
void exercise() {
    constexpr string_view letters="abcdefghijklmnopqrstuvwxyz0123456789_";
    string name=word(letters,24);
    string value=word("abcABC0-19 ._:/$#=+\t",64);
    string key="K_"+name;
    string line=(rng()%2?"\t":" ")+key+"=\""+value+"\"\r\n";
    require(config("# fixture\n"+line)==Settings{{key,value}},"config value");
    rejects<std::invalid_argument>([&]{config(line+line);});
    rejects<std::invalid_argument>([&]{config(line+string(1,'\0'));});

    string option="--name="+value;
    std::array<string_view,5> args{"--flag",option,"--",name,"--flag"};
    auto result=parse(args,{"--flag"},{"--name"});
    require(result.named==Settings{{"--name",value},{"--flag",""}} &&
            result.positional==std::vector<string_view>{name,"--flag"},"CLI terminator");
    args[2]=iteration%2?"--flag":string_view(option);
    rejects<UsageError>([&]{parse(args,{"--flag"},{"--name"});});

    string id="6.18."+std::to_string(rng()%10000)+"-eaidk310-v"+name;
    require(storage::kernel_id(id) && !storage::kernel_id(id+"/x"),"kernel component");
    string menu="default\t"+name+"\r\nLABEL old-"+name+"\nLABEL "+name+"\n";
    string image=" LINUX /Image-"+id+"\n";
    auto parsed=storage::parse_menu(menu+image);
    require(parsed.selected==name && parsed.entries.size()==2 && parsed.entries[0].second.empty() &&
            parsed.entries[1].first==name && parsed.entries[1].second.at("LINUX")=="/Image-"+id,"selected label");
    rejects<std::runtime_error>([&]{storage::parse_menu(menu+image+image);});
    rejects<std::runtime_error>([&]{storage::parse_menu(menu+"label "+name+"\n");});
}
}
int main() {
    for (;iteration<4096;++iteration) exercise();
    string cfg="X="+string(65534,'a');
    require(config(cfg).at("X").size()==65534,"config limit");
    rejects<std::invalid_argument>([&]{config(cfg+"a");});
    string entries="DEFAULT n0\n";
    for (unsigned i=0;i<64;++i) entries+="LABEL n"+std::to_string(i)+"\n";
    require(storage::parse_menu(entries).entries.size()==64,"label limit");
    rejects<std::runtime_error>([&]{storage::parse_menu(entries+"LABEL n64\n");});
    std::printf("seed=%u cases=%u boundary=4\n",seed,iteration);
}
