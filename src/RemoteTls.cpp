// Stage A only. No local streaming, radio buffers, Wi-Fi retries or SD access.
#include "RemoteSocket.h"
#include "RemoteHttp.h"
#include "RemoteRoot.h"
#include "RemoteArena.h"
#include "WifiProbe.h"
#include <new>
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_ciphersuites.h>
#include <mbedtls/x509_crt.h>

namespace remote {
namespace {
std::atomic_flag inFlight=ATOMIC_FLAG_INIT;
constexpr uint32_t internal=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
constexpr uint32_t external=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
unsigned available() {return heap_caps_get_free_size(internal);}
unsigned largest() {return heap_caps_get_largest_free_block(internal);}

struct Metrics {
  uint32_t began,before,big,psram;
  unsigned low=UINT32_MAX,small=UINT32_MAX,chain=0;
  size_t peak=0;
  int error=0;
  void sample() {
    low=std::min(low,available());
    small=std::min(small,largest());
  }
  void report(Result result,unsigned rows) {
    // One event per manual test, after cleanup. Only numeric diagnostics.
    char line[240];
    int n=snprintf(line,sizeof(line),
      "[TLS] result=%u code=%d rows=%u depth=%u ms=%u heap=%u/%u/%u min=%u block=%u/%u/%u "
      "ps=%u/%u peak=%u alloc=%u/%u large=%u fail=%u stack=%u\n",
      unsigned(result),error,rows,chain,unsigned(millis()-began),unsigned(before),low,
      available(),unsigned(heap_caps_get_minimum_free_size(internal)),unsigned(big),small,
      largest(),unsigned(psram),unsigned(heap_caps_get_free_size(external)),unsigned(peak),
      tlsHeap.allocations,tlsHeap.frees,tlsHeap.large,tlsHeap.failed,
      unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    if(n>0 && size_t(n)<sizeof(line)) Serial.write(reinterpret_cast<uint8_t*>(line),size_t(n));
  }
};

// No external ownership of any mbedTLS object. Even partial setup is freed
// before unbinding the task from its allocation domain.
struct Connection {
  Socket& link;
  Metrics& stats;
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config config;
  mbedtls_x509_crt root;
  mbedtls_entropy_context entropy;
  mbedtls_ctr_drbg_context rng;
  Request request;
  Response response;
  uint8_t buffer[1024];
  bool leaf=false;
  Connection(Socket& s,Metrics& m):link(s),stats(m) {
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&config);
    mbedtls_x509_crt_init(&root);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&rng);
  }
  ~Connection() {
    request.clear();
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&config);
    mbedtls_x509_crt_free(&root);
    mbedtls_ctr_drbg_free(&rng);
    mbedtls_entropy_free(&entropy);
  }
  static int verify(void* ctx,mbedtls_x509_crt* cert,int depth,uint32_t* flags) {
    auto& self=*static_cast<Connection*>(ctx);
    struct tm now{};
    if(!cert || !self.link.now(now)) return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    *flags=verifyDates(cert->valid_from,cert->valid_to,now,*flags,
                        MBEDTLS_X509_BADCERT_FUTURE,MBEDTLS_X509_BADCERT_EXPIRED);
    if(!depth) self.leaf=true;
    ++self.stats.chain;
    self.stats.sample();
    return 0;
  }
  static int sendData(void* ctx,const unsigned char* bytes,size_t size) {
    auto& sock=*static_cast<Socket*>(ctx);
    if(!sock.active()) return MBEDTLS_ERR_SSL_TIMEOUT;
    int n=::send(sock.fd,bytes,size,MSG_DONTWAIT);
    if(n>0) return n;
    return n<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)
      ?MBEDTLS_ERR_SSL_WANT_WRITE:MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  static int receive(void* ctx,unsigned char* bytes,size_t size) {
    auto& sock=*static_cast<Socket*>(ctx);
    if(!sock.active()) return MBEDTLS_ERR_SSL_TIMEOUT;
    int n=::recv(sock.fd,bytes,size,MSG_DONTWAIT);
    if(n>=0) return n;
    return errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR
      ?MBEDTLS_ERR_SSL_WANT_READ:MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  static bool pending(int rc) {
    return rc==MBEDTLS_ERR_SSL_WANT_READ || rc==MBEDTLS_ERR_SSL_WANT_WRITE;
  }
  bool ok(int rc) {
    if(rc) stats.error=rc;
    return !rc;
  }
  Result authenticate() {
    static const int suites[]={MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,0};
    static const char* protocols[]={"http/1.1",nullptr};
    if(!ok(mbedtls_ctr_drbg_seed(&rng,mbedtls_entropy_func,&entropy,nullptr,0)) ||
       !ok(mbedtls_x509_crt_parse_der(&root,rootX1,sizeof(rootX1))) ||
       !ok(mbedtls_ssl_config_defaults(&config,MBEDTLS_SSL_IS_CLIENT,
                MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT)) ||
       !ok(mbedtls_ssl_conf_alpn_protocols(&config,protocols))) return Result::Security;
    mbedtls_ssl_conf_rng(&config,mbedtls_ctr_drbg_random,&rng);
    mbedtls_ssl_conf_authmode(&config,MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&config,&root,nullptr);
    mbedtls_ssl_conf_verify(&config,verify,this);
    mbedtls_ssl_conf_ciphersuites(&config,suites);
    mbedtls_ssl_conf_min_version(&config,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
    mbedtls_ssl_conf_max_version(&config,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
#if defined(MBEDTLS_SSL_SESSION_TICKETS)
    mbedtls_ssl_conf_session_tickets(&config,MBEDTLS_SSL_SESSION_TICKETS_DISABLED);
#endif
    if(!ok(mbedtls_ssl_setup(&ssl,&config))) return Result::Security;
    if(tlsHeap.large<2 || !tlsHeap.owns(ssl.in_buf) || !tlsHeap.owns(ssl.out_buf))
      return Result::Allocator;
    if(!ok(mbedtls_ssl_set_hostname(&ssl,host))) return Result::Security;
    mbedtls_ssl_set_bio(&ssl,&link,sendData,receive,nullptr);
    while(link.active()) {
      stats.sample();
      if(available()<12288 || largest()<4096) return Result::Memory;
      int rc=mbedtls_ssl_handshake(&ssl);
      if(pending(rc)) {delay(5);continue;}
      if(!ok(rc) || !leaf || stats.chain<2 || mbedtls_ssl_get_verify_result(&ssl)!=0 ||
          !mbedtls_ssl_get_peer_cert(&ssl)) return Result::Security;
      return Result::Success;
    }
    return Result::Timeout;
  }
  Result exchange() {
    Result r=authenticate();
    if(r!=Result::Success) return r;
    if(!link.active() || !request.make(link.probe.input,mbedtls_base64_encode))
      return Result::Security;
    link.probe.input.clear();
    size_t sent=0;
    while(link.active() && sent<request.used) {
      int rc=mbedtls_ssl_write(&ssl,request.bytes+sent,request.used-sent);
      if(pending(rc)) {delay(5);continue;}
      if(rc<=0) {stats.error=rc;return Result::Tcp;}
      sent+=size_t(rc);
    }
    request.clear();
    while(link.active()) {
      stats.sample();
      int rc=mbedtls_ssl_read(&ssl,buffer,sizeof(buffer));
      if(pending(rc)) {delay(5);continue;}
      if(rc<=0) {
        stats.error=rc;
        return response.eof(rc==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY);
      }
      r=response.append(buffer,size_t(rc));
      if(r!=Result::Running) return r;
      delay(1);
    }
    return Result::Timeout;
  }
};

Result run(Probe& probe,Metrics& stats) {
  Socket link(probe,stats.began);
  if(!link.sync()) return Result::Clock;
  uint32_t address;
  if(!link.resolve(host,address)) return Result::Dns;
  if(!link.open(address,true)) return Result::Tcp;
  stats.sample();
  if(!link.active() || available()<14336 || largest()<4096) return Result::Memory;
  void* storage=radioWifi::external(sizeof(Connection));
  if(!storage) return Result::Memory;
  Result result=Result::Memory;
  if(tlsHeap.begin()) {
    // Confirm actual redirection before asking the library for record buffers.
    void* check=mbedtls_calloc(1,32);
    const bool intercepted=check && tlsHeap.owns(check);
    mbedtls_free(check);
    if(!intercepted || tlsHeap.allocations!=1 || tlsHeap.frees!=1) result=Result::Allocator;
    else {
      Connection* session=new(storage) Connection(link,stats);
      result=session->exchange();
      link.closeFd();
      if(result==Result::Success && link.active()) {
        radioWifi::CatalogueAllocator allocator;
        JsonDocument doc(&allocator);
        probe.stations=session->response.count(doc);
        if(!probe.stations) result=Result::Protocol;
      }
      session->~Connection();
    }
    if(!tlsHeap.end(stats.peak)) result=Result::Allocator;
    else if(tlsHeap.failed) result=Result::Memory;
  }
  radioWifi::wipe(storage,sizeof(Connection));
  heap_caps_free(storage);
  return result;
}

struct Job {
  Probe* probe;
  Metrics stats;
};
Job job;
void worker(void*) {
  auto& probe=*job.probe;
  auto& stats=job.stats;
  stats.sample();
  Result r=run(probe,stats);
  if(expired(millis(),stats.began)) r=Result::Timeout;
  if(probe.stop.load()) r=Result::Cancelled;
  probe.input.clear();
  stats.sample();
  stats.report(r,probe.stations);
  probe.finish(r);
  inFlight.clear();
  vTaskDelete(nullptr);
}
}

bool Probe::start(const Credentials& pair) {
  if(!pair.valid() || running() || inFlight.test_and_set()) return false;
  auto& stats=job.stats;
  stats=Metrics{};
  stats.began=millis();
  stats.before=available();stats.big=largest();stats.psram=heap_caps_get_free_size(external);
  tlsHeap.allocations=tlsHeap.frees=tlsHeap.failed=tlsHeap.large=0;
  if(admit(stats.before,stats.big,heap_caps_get_largest_free_block(external))) {
    job.probe=this;
    input=pair;stations=0;stop=false;state=Result::Running;
    // ESP-IDF stack units are bytes. Idle priority, CPU 1, manual test only.
    if(xTaskCreatePinnedToCore(worker,"awc-test",taskBytes,nullptr,tskIDLE_PRIORITY,
                               nullptr,1)==pdPASS) return true;
    finish(Result::Memory);
  }
  inFlight.clear();
  return false;
}
}
