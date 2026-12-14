// Stage A only. No local streaming, radio buffers, Wi-Fi retries or SD access.
#include "RemoteSocket.h"
#include "PeriodicReport.h"
#include "RemoteHttp.h"
#include "RemoteRoot.h"
#include "RemoteArena.h"
#include "WifiProbe.h"
#include <new>
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ecp.h>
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
  uint32_t began,before,big,psram,psBlock;
  unsigned low=UINT32_MAX,small=UINT32_MAX,chain=0;
  size_t peak=0;
  int error=0;
  bool pressure=false;
  uint32_t checked=0;
  void sample() {
    low=std::min(low,available());
    small=std::min(small,largest());
  }
  bool check(bool force) {
    if(pressure) return false;
    const uint32_t now=millis();
    if(force || now-checked>=25) {
      checked=now;
      sample();
      pressure=!healthy(low,small);
    }
    return !pressure;
  }
};

// Only loopTask starts and reaps tests. The worker is pinned to the
// same core so it cannot still be executing when loopTask deletes it.
static_assert(CONFIG_ARDUINO_RUNNING_CORE==1,"Review TLS worker ownership");
struct Job {
  Probe* probe=nullptr;
  TaskHandle_t worker=nullptr;
  Metrics stats{};
};
Job job;
bool pressureOk(bool force) {return job.stats.check(force);}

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
  Response& response;
  uint8_t buffer[1024];
  bool leaf=false;
  Connection(Socket& s,Metrics& m,Response& body):link(s),stats(m),response(body) {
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
    if(!self.link.active(true)) return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    return 0;
  }
  // Include the existing active/pressure check. Compute the socket return
  // value before timing finishes so a clock read cannot disturb errno.
  struct BioTimer {
    Profile& profile;
    bool read;
    uint32_t start;
    ~BioTimer(){profile.socketTime(read,uint32_t(esp_timer_get_time())-start);}
  };
  static int sendData(void* ctx,const unsigned char* bytes,size_t size) {
    auto& sock=*static_cast<Socket*>(ctx);
    BioTimer timer{sock.probe.profile,false,uint32_t(esp_timer_get_time())};
    if(!sock.active()) return MBEDTLS_ERR_SSL_TIMEOUT;
    int n=::send(sock.fd,bytes,size,MSG_DONTWAIT);
    if(n>0) return n;
    return n<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)
      ?MBEDTLS_ERR_SSL_WANT_WRITE:MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  static int receive(void* ctx,unsigned char* bytes,size_t size) {
    auto& sock=*static_cast<Socket*>(ctx);
    BioTimer timer{sock.probe.profile,true,uint32_t(esp_timer_get_time())};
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
    // Permit key-type changes at renewal, retaining forward secrecy and AEAD.
    static const int suites[]={
      MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
      MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
      MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
      MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,0};
    static const mbedtls_ecp_group_id curves[]={
      MBEDTLS_ECP_DP_SECP256R1,MBEDTLS_ECP_DP_SECP384R1,MBEDTLS_ECP_DP_NONE};
    static const char* protocols[]={"http/1.1",nullptr};
    if(!link.active(true) || !ok(mbedtls_ctr_drbg_seed(&rng,mbedtls_entropy_func,&entropy,nullptr,0)) ||
       !link.active(true) || !ok(mbedtls_x509_crt_parse_der(&root,rootX1,sizeof(rootX1))) ||
       !link.active(true) || !ok(mbedtls_ssl_config_defaults(&config,MBEDTLS_SSL_IS_CLIENT,
                MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT)) ||
       !ok(mbedtls_ssl_conf_alpn_protocols(&config,protocols))) return Result::Security;
    mbedtls_ssl_conf_rng(&config,mbedtls_ctr_drbg_random,&rng);
    mbedtls_ssl_conf_authmode(&config,MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&config,&root,nullptr);
    mbedtls_ssl_conf_verify(&config,verify,this);
    mbedtls_ssl_conf_ciphersuites(&config,suites);
    mbedtls_ssl_conf_curves(&config,curves);
#if defined(MBEDTLS_SSL_RENEGOTIATION)
    mbedtls_ssl_conf_renegotiation(&config,MBEDTLS_SSL_RENEGOTIATION_DISABLED);
#endif
    mbedtls_ssl_conf_min_version(&config,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
    mbedtls_ssl_conf_max_version(&config,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
#if defined(MBEDTLS_SSL_SESSION_TICKETS)
    mbedtls_ssl_conf_session_tickets(&config,MBEDTLS_SSL_SESSION_TICKETS_DISABLED);
#endif
    if(!link.active(true) || !ok(mbedtls_ssl_setup(&ssl,&config))) return Result::Security;
    if(tlsHeap.large<2 || !tlsHeap.owns(ssl.in_buf) || !tlsHeap.owns(ssl.out_buf))
      return Result::Allocator;
    if(!link.active(true) || !ok(mbedtls_ssl_set_hostname(&ssl,host))) return Result::Security;
    mbedtls_ssl_set_bio(&ssl,&link,sendData,receive,nullptr);
    link.stage(Stage::Handshake);
    while(ssl.state!=MBEDTLS_SSL_HANDSHAKE_OVER) {
      if(!link.active(true)) return Result::Timeout;
      const unsigned previous=unsigned(ssl.state);
      auto& profile=link.probe.profile;
      profile.beginStep(previous,tlsHeap.allocations,tlsHeap.frees);
      const uint32_t before=millis();
      const uint32_t start=uint32_t(esp_timer_get_time());
      const int rc=mbedtls_ssl_handshake_step(&ssl);
      profile.finishStep(unsigned(ssl.state),uint32_t(esp_timer_get_time())-start,
                         tlsHeap.allocations,tlsHeap.frees,rc==MBEDTLS_ERR_SSL_WANT_READ,
                         rc==MBEDTLS_ERR_SSL_WANT_WRITE);
      link.time().step(previous,unsigned(ssl.state),millis()-before);
      if(pending(rc)) {link.wait(rc==MBEDTLS_ERR_SSL_WANT_READ?Timing::Read:Timing::Write,5);continue;}
      if(!ok(rc)) return Result::Security;
      link.wait(Timing::Yield,1); // yield between protocol states, including CPU-only progress
    }
    if(!leaf || stats.chain<2 || mbedtls_ssl_get_verify_result(&ssl)!=0 ||
        !mbedtls_ssl_get_peer_cert(&ssl)) return Result::Security;
    const char* suite=mbedtls_ssl_get_ciphersuite(&ssl);
    if(suite) link.probe.profile.suite=mbedtls_ssl_get_ciphersuite_id(suite);
    return Result::Success;
  }
  Result exchange() {
    Result r=authenticate();
    if(r!=Result::Success) return r;
    link.stage(Stage::Send);
    if(!link.active(true) || !request.make(link.probe.input,mbedtls_base64_encode))
      return Result::Security;
    link.probe.input.clear();
    size_t sent=0;
    while(sent<request.used) {
      if(!link.active(true)) return Result::Timeout;
      int rc=mbedtls_ssl_write(&ssl,request.bytes+sent,request.used-sent);
      if(pending(rc)) {link.wait(rc==MBEDTLS_ERR_SSL_WANT_READ?Timing::Read:Timing::Write,5);continue;}
      if(rc<=0) {stats.error=rc;return Result::Tcp;}
      sent+=size_t(rc);
    }
    request.clear();
    link.stage(Stage::Receive);
    while(link.active(true)) {
      int rc=mbedtls_ssl_read(&ssl,buffer,sizeof(buffer));
      if(pending(rc)) {link.wait(rc==MBEDTLS_ERR_SSL_WANT_READ?Timing::Read:Timing::Write,5);continue;}
      if(rc<=0) {
        stats.error=rc;
        return response.eof(rc==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY);
      }
      link.time().rx+=unsigned(rc);
      r=response.append(buffer,size_t(rc));
      if(r!=Result::Running) return r;
      link.wait(Timing::Yield,1);
    }
    return Result::Timeout;
  }
};

// Preserve the catalogue validator and PSRAM-only allocation policy. Check
// cancellation and pressure on growth, even inside deserializeJson().
struct CheckedJson : radioWifi::CatalogueAllocator {
  Socket& link;
  bool exhausted=false;
  explicit CheckedJson(Socket& s):link(s) {}
  void* allocate(size_t n) override {
    if(!link.active()) return nullptr;
    void* p=CatalogueAllocator::allocate(n);
    if(n && !p) exhausted=true;
    return p;
  }
  void* reallocate(void* p,size_t n) override {
    if(n && !link.active()) return nullptr;
    void* result=CatalogueAllocator::reallocate(p,n);
    if(n && !result) exhausted=true;
    return result;
  }
};

Result exchange(Socket& link,Metrics& stats,Response& body) {
  if(!link.active(true)) return Result::Timeout;
  void* storage=radioWifi::external(sizeof(Connection));
  if(!storage) return Result::Memory;
  Result result=Result::Memory;
  if(link.active(true) && tlsHeap.begin(&link.probe.profile)) {
    // Confirm actual redirection before asking the library for record buffers.
    void* check=mbedtls_calloc(1,32);
    const bool intercepted=check && tlsHeap.owns(check);
    mbedtls_free(check);
    if(!intercepted || tlsHeap.allocations!=1 || tlsHeap.frees!=1) result=Result::Allocator;
    else if(link.active(true)) {
      Connection* session=new(storage) Connection(link,stats,body);
      result=session->exchange();
      link.probe.cleanup(tlsHeap.failed?Result::Memory:result,millis());
      session->~Connection(); // wipes the request on every exit, including partial sends
    }
    link.probe.cleanup(result,millis());
    if(!tlsHeap.end(stats.peak)) result=Result::Allocator;
    else if(tlsHeap.failed) result=Result::Memory;
  }
  radioWifi::wipe(storage,sizeof(Connection));
  heap_caps_free(storage);
  return result;
}

Result run(Probe& probe,Metrics& stats) {
  Socket link(probe,pressureOk);
  auto abortStage=[&](Result r) {
    probe.cleanup(r,millis());
    return r;
  };
  if(!link.active(true) || !link.sync()) return abortStage(Result::Clock);
  uint32_t address;
  link.stage(Stage::RadioDns);
  if(!link.resolve(host,address)) return abortStage(Result::Dns);
  link.stage(Stage::Tcp);
  if(!link.open(address,true)) return abortStage(Result::Tcp);
  link.stage(Stage::Setup);
  if(!link.active(true)) return abortStage(Result::Timeout);
  void* storage=radioWifi::external(sizeof(Response));
  if(!storage) return abortStage(Result::Memory);
  auto* body=new(storage) Response{};
  Result result=exchange(link,stats,*body);
  probe.cleanup(result,millis());
  probe.input.clear();
  link.closeFd();
  // The arena, TLS buffers and TCP socket are gone before parsing.
  if(result==Result::Success && link.active(true)) {
    link.stage(Stage::Json);
    CheckedJson allocator(link);
    JsonDocument doc(&allocator);
    probe.stations=body->count(doc);
    if(!probe.stations) result=allocator.exhausted?Result::Memory:Result::Protocol;
    if(!link.active(true) && result==Result::Success) result=Result::Timeout;
    probe.cleanup(result,millis());
  }
  body->~Response();
  radioWifi::wipe(storage,sizeof(Response));
  heap_caps_free(storage);
  return result;
}

void worker(void*) {
  auto& probe=*job.probe;
  auto& stats=job.stats;
  Result r=run(probe,stats);
  probe.input.clear();
  stats.check(true);
  probe.timing.btEnd=sampleLink();
  r=probe.timing.complete(r,millis(),stats.pressure,probe.stop.load());
  // No resources, locks or stack destructors outstanding past publication.
  probe.finish(r);
  for(;;) vTaskSuspend(nullptr);
}
}

bool Probe::reap() {
  if(xPortGetCoreID()!=1 || !job.worker || job.probe!=this ||
     job.worker==xTaskGetCurrentTaskHandle()) return false;
  // loopTask runs on CPU 1. Unlike self-deletion, IDF 4.4.7 releases
  // a non-running same-core task's stack and TCB here, before another test.
  const unsigned watermark=uxTaskGetStackHighWaterMark(job.worker);
  vTaskDelete(job.worker);
  // Capture heap after stack reclamation, before releasing single-flight ownership.
  const auto& s=job.stats;
  pending.denied=Admission::Ok;
  pending.time=timing;
  frozen=profile;
  pending.result=stop.load()?Result::Cancelled:state.load();
  pending.rows=pending.result==Result::Success?stations:0;
  pending.before=s.before;pending.big=s.big;pending.psram=s.psram;
  pending.low=s.low;pending.small=s.small;pending.pressure=s.pressure;
  pending.after=available();pending.block=largest();
  pending.minimum=heap_caps_get_minimum_free_size(internal);
  pending.psAfter=heap_caps_get_free_size(external);
  pending.stack=watermark;pending.peak=s.peak;pending.code=s.error;pending.chain=s.chain;
  pending.alloc=tlsHeap.allocations;pending.freed=tlsHeap.frees;
  pending.large=tlsHeap.large;pending.failed=tlsHeap.failed;
  job.worker=nullptr;
  job.probe=nullptr;
  inFlight.clear();
  return true;
}

// Offline provisioning has no display task or active decoder. During normal
// playback only the existing deferred UART consumer writes these lines.
struct Offline {
  void printf(const char* fmt,...) {
    char line[192];
    va_list args;
    va_start(args,fmt);
    const int n=vsnprintf(line,sizeof(line),fmt,args);
    va_end(args);
    if(n>0 && size_t(n)<sizeof(line)) Serial.write(reinterpret_cast<uint8_t*>(line),size_t(n));
  }
};

bool Probe::emit(PeriodicReport* out) {
  if(pending.result==Result::Idle && pending.denied==Admission::Ok) return false;
  if(out) {
    if(!out->idle()) return false;
    pending.print(*out);
    if(pending.denied==Admission::Ok) frozen.print(*out);
    if(!out->publishEvent()) return false;
  } else {
    Offline serial;
    pending.print(serial);
    if(pending.denied==Admission::Ok) frozen.print(serial);
  }
  pending.result=Result::Idle;
  pending.denied=Admission::Ok;
  return true;
}

bool Probe::reject(Admission why) {
  // Coalesce rapid refusals while a completed attempt awaits the UART.
  if(pending.result==Result::Idle) {
    pending.denied=why;
    pending.before=available();pending.big=largest();
    pending.external=heap_caps_get_largest_free_block(external);
  }
  return false;
}

bool Probe::start(const Credentials& pair) {
  if(!pair.valid()) return reject(Admission::Invalid);
  if(xPortGetCoreID()!=1) return reject(Admission::Core);
  if(state.load()!=Result::Idle || inFlight.test_and_set()) return reject(Admission::Busy);
  auto& stats=job.stats;
  stats=Metrics{};
  stats.began=millis();
  stats.before=available();stats.big=largest();stats.psram=heap_caps_get_free_size(external);
  tlsHeap.allocations=tlsHeap.frees=tlsHeap.failed=tlsHeap.large=0;
  stats.psBlock=heap_caps_get_largest_free_block(external);
  Admission why=admission(stats.before,stats.big,stats.psBlock);
  if(why==Admission::Ok) {
    profile.reset();
    timing=Timing{};
    observed.store(Stage::Start);
    timing.begin(stats.began,sampleLink());
    job.probe=this;
    input=pair;stations=0;stop=false;state=Result::Running;
    // ESP-IDF stack units are bytes. Idle priority, CPU 1, manual test only.
    if(xTaskCreatePinnedToCore(worker,"awc-test",taskBytes,nullptr,tskIDLE_PRIORITY,
                               &job.worker,1)==pdPASS) return true;
    job.worker=nullptr;
    job.probe=nullptr;
    input.clear();
    state=Result::Idle;
    why=Admission::Task;
  }
  if(pending.result==Result::Idle) {
    pending.denied=why;
    pending.before=stats.before;pending.big=stats.big;pending.external=stats.psBlock;
  }
  inFlight.clear();
  return false;
}
}
