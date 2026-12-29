#pragma once
#include "io.hpp"
#include <functional>

namespace eaidk::update {
using Systemctl = std::function<bool(std::string_view)>;
bool feeder_ready(const Path &root,const Systemctl &ctl);
int deploy_feeder(const Path &root,const Systemctl &ctl);
int install_feeder();
bool feeder_control(std::string_view action);
bool loaded_feeder(std::string_view properties);
bool idle_feeder(std::string_view properties);
bool watchdog_idle(const Path &root,const Systemctl &ctl);
using ServiceSnapshot = std::function<std::string()>;
bool watchdog_active(const Path &root,const Systemctl &ctl,const ServiceSnapshot &snapshot);
std::string feeder_snapshot();
}
