#include "gateway.hpp"
#include <arpa/inet.h>
#include <charconv>
#include <memory>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <ostream>
#include <poll.h>

namespace eaidk::gateway {
namespace {
template<auto Free, class T> auto own(T *p) {
    if (!p) throw std::runtime_error("OpenSSL object unavailable");
    return std::unique_ptr<T,decltype(Free)>(p,Free);
}
auto pem(const Path &path) {
    auto bytes=read_file(path,65536);
    auto bio=own<BIO_free>(BIO_new_mem_buf(bytes.data(),static_cast<int>(bytes.size())));
    return own<X509_free>(PEM_read_bio_X509(bio.get(),nullptr,nullptr,nullptr));
}
std::string expiry(X509 *cert,bool &warn) {
    auto end=X509_get0_notAfter(cert);
    auto bio=own<BIO_free>(BIO_new(BIO_s_mem()));
    if (ASN1_TIME_print(bio.get(),end)!=1) throw std::runtime_error("invalid certificate expiry");
    auto limit=std::time(nullptr)+2592000;
    if (X509_cmp_time(end,&limit)<=0) warn=true;
    char *buf=nullptr;
    long n=BIO_get_mem_data(bio.get(),&buf);
    if (n<=0) throw std::runtime_error("missing certificate expiry");
    return {buf,static_cast<size_t>(n)};
}
bool ready(int fd,short events,Clock::time_point until) {
    pollfd p{fd,events,0};
    for (;;) {
        auto left=std::chrono::ceil<std::chrono::milliseconds>(until-Clock::now()).count();
        if (left<=0) return false;
        int n=poll(&p,1,static_cast<int>(left));
        if (n<0 && errno==EINTR) continue;
        return n==1 && (p.revents&events);
    }
}
bool connect6(int fd,const std::string &endpoint,Clock::time_point until) {
    auto split=endpoint.find("]:");
    if (!endpoint.starts_with('[') || split==endpoint.npos) return false;
    sockaddr_in6 addr{};
    addr.sin6_family=AF_INET6;
    uint16_t port=0;
    auto end=endpoint.data()+endpoint.size();
    auto [tail,ec]=std::from_chars(endpoint.data()+split+2,end,port);
    if (ec!=std::errc{} || tail!=end || !port ||
        inet_pton(AF_INET6,endpoint.substr(1,split-1).c_str(),&addr.sin6_addr)!=1 ||
        IN6_IS_ADDR_V4MAPPED(&addr.sin6_addr)) return false;
    addr.sin6_port=htons(port);
    if (!connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof addr)) return true;
    if (errno!=EINPROGRESS || !ready(fd,POLLOUT,until)) return false;
    int error=0;
    socklen_t size=sizeof error;
    return !getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&size) && !error;
}
bool handshake(SSL *ssl,int fd,Clock::time_point until) {
    while (Clock::now()<until) {
        ERR_clear_error();
        int rc=SSL_connect(ssl);
        if (rc==1) return SSL_get_verify_result(ssl)==X509_V_OK;
        int error=SSL_get_error(ssl,rc);
        if (error!=SSL_ERROR_WANT_READ && error!=SSL_ERROR_WANT_WRITE) return false;
        if (!ready(fd,error==SSL_ERROR_WANT_READ?POLLIN:POLLOUT,until)) return false;
    }
    return false;
}
}

bool Certificate::verify(std::ostream *report,bool &warning) const try {
    warning=false;
    if (name.empty() || name.size()>253 || name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=name.npos) return false;
    auto issuer=pem(ca);
    // A fresh store contains only the dedicated issuer, never OS roots.
    auto ctx=own<SSL_CTX_free>(SSL_CTX_new(TLS_client_method()));
    auto store=SSL_CTX_get_cert_store(ctx.get());
    if (X509_check_ca(issuer.get())<=0 || X509_STORE_add_cert(store,issuer.get())!=1) return false;
    std::string leafEnd;
    if (board) {
        auto until=Clock::now()+std::chrono::seconds(6);
        Fd fd(socket(AF_INET6,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0));
        if (!connect6(fd.get(),endpoint,until)) return false;
        SSL_CTX_set_verify(ctx.get(),SSL_VERIFY_PEER,nullptr);
        auto ssl=own<SSL_free>(SSL_new(ctx.get()));
        if (SSL_set_fd(ssl.get(),fd.get())!=1 || SSL_set_tlsext_host_name(ssl.get(),name.c_str())!=1 ||
            SSL_set1_host(ssl.get(),name.c_str())!=1 || !handshake(ssl.get(),fd.get(),until)) return false;
        auto peer=own<X509_free>(SSL_get1_peer_certificate(ssl.get()));
        leafEnd=expiry(peer.get(),warning);
        SSL_shutdown(ssl.get());
    } else {
        auto server=pem(leaf);
        auto check=own<X509_STORE_CTX_free>(X509_STORE_CTX_new());
        if (X509_STORE_CTX_init(check.get(),store,server.get(),nullptr)!=1 ||
            X509_STORE_CTX_set_purpose(check.get(),X509_PURPOSE_SSL_SERVER)!=1 ||
            X509_VERIFY_PARAM_set1_host(X509_STORE_CTX_get0_param(check.get()),name.c_str(),name.size())!=1 ||
            X509_verify_cert(check.get())!=1) return false;
        leafEnd=expiry(server.get(),warning);
    }
    auto caEnd=expiry(issuer.get(),warning);
    if (report) *report<<(board?"tls_live":"tls_disk")<<"=verified\nleaf_expiry="<<leafEnd
        <<"\nca_expiry="<<caEnd<<"\nexpiry_warning_30d="<<int(warning)<<'\n';
    return true;
} catch (const std::exception &) { return false; }

int Certificate::status(std::ostream &report) const {
    bool warn=false;
    if (verify(&report,warn)) return warn?1:0;
    report<<(board?"tls_live=failed-or-unreachable\n":"tls_disk=invalid\n");
    return 1;
}
}
