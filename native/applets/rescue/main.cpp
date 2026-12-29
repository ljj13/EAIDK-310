#include "rescue.hpp"
#include <iostream>
namespace eaidk {
int bootstate(Args);
int rescue(Args args) {
    if (args.size()!=1) throw UsageError("expected one rescue command");
    auto op=args.front();
    if (op=="--help" || op=="-h") {
        std::cout<<"Usage: eaidk-rescue gpt | bootstate\n";
        return 0;
    }
    if (op!="bootstate" && op!="gpt") throw UsageError("unknown rescue command");
    auto disk=recovery::emmc(false);
    if (op=="bootstate") {
        constexpr std::string_view inspect[]={"inspect","--backend","raw","--raw-device","/dev/mmcblk2","--strict","--json"};
        return bootstate(inspect);
    }
    auto result=run({"/usr/sbin/sfdisk","-d","/dev/mmcblk2"});
    std::cout<<result.out;
    std::cerr<<result.err;
    recovery::check_gpt(disk.get());
    return result.ok()?0:1;
}
}
