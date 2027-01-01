#pragma once
#include "runtime.hpp"
#include "bundle.hpp"
#include "ota_store.hpp"

namespace eaidk::update {
json verify_bundle(const Path &file,const storage::Archive &archive,std::string_view expected={},storage::Payload *payload=nullptr);
int stage(const Path &dir,const Path &file);
storage::Payload staged_payload(const Path &dir,const json &state,const std::string &id);
// Caller holds the OTA store lock and supplies an already verified staged payload.
std::string install_modules(const Path &modules,const Path &root,const storage::Payload &payload,
                            const std::string &id,const std::string &digest,bool verify_only=false);
struct Conflict : std::runtime_error { using std::runtime_error::runtime_error; };
json install_boot(const Path &boot,const Path &root,const storage::Payload &payload,bool verify_only=false);
struct InstallPlan { json details; std::string verified_modules; };
InstallPlan install_plan(const Path &boot,const Path &modules,const Path &root,const std::string &id,
                         const storage::Payload &payload,const std::string &digest,const std::string *prior_menu=nullptr);
int plan_query(const Path &dir,const Path &boot,const Path &modules,const std::string &id,bool machine);
std::string stable_uuid(const std::string &args);
std::string mounted_uuid(const std::string &append);
struct Candidate {
    Path path;
    std::string text;
    json identity;
    void verify() const;
    void publish() const;
};
// Caller holds Store, verifies installed payload and authorizes the transition.
// Persist the exact before image and expected after digest before publishing.
struct Promotion {
    Path path;
    std::string before,after,label;
    void publish() const;
};
Promotion promotion(const Candidate &trial,const std::string &original);
struct CommitFiles { Candidate trial; Promotion menu; std::string files_digest; };
CommitFiles commit_files(const Path &dir,const Path &boot,const Path &modules,const json &state,
                         const std::string &running_uuid,const std::string &before);
Candidate candidate(const Path &boot,const json &plan,const std::string &id,const std::string &digest,
                    const std::string &running_uuid,bool hang);
// Menu evidence only. Never authorizes a transition or publishes a file.
json known_good_menu(const Path &boot,const json &plan,const std::string &id,const std::string &digest,
                     const std::string &running_uuid,const std::string &original);
// Caller independently pins the bundle digest and supplies the live stable APPEND.
json known_good_files(const Path &boot,const Path &modules,const Path &file,const Path &scratch,
                      const json &state,const std::string &pin,const std::string &append,const std::string &uuid);
int bundle_query(Args args,bool machine);
Fd install_disk(const Path &boot,const Path &modules,const std::string &append);
int arm(const Settings &opts,const Path &dir,const Path &boot,const Path &modules);
bool arm_platform(const Settings &opts,const Path &dir,const Path &boot,const Path &modules);
bool idle_platform(const Path &boot);
int install_candidate(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,bool hang);
// Read-only file contract. Caller holds Store and separately verifies mount, RAW, watchdog and authorization.
Candidate verify_installed(const Path &dir,const Path &boot,const Path &modules,const json &state,
                           const std::string &running_uuid);
}
