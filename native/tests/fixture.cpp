#include "applet.hpp"
namespace eaidk {
int echo(Args args) { return args.size() == 1 && args[0] == "--literal" ? 0 : 3; }
}
