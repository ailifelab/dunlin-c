/* Independent C++17 consumer, separately linked unchanged C11 component. */
#include <dunlin/result_capture.h>
/* Existing dependency header lacks C++ guards; isolate its C linkage here. */
extern "C" {
#include <dunlin/content_hash.h>
}
#include <json-c/json_object.h>
#include <json-c/json_tokener.h>
#include <cassert>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <type_traits>
static int coordinator(void *) { return 1; }
static ah_status stop(void *) { return AH_DONE; }
static ah_status route(void *u,const ah_tool_reservation_view_v1 *,dl_result_capture_route_bound *b) {
 b->raw_bytes=128;b->paired_json_bytes=1024;b->complete_enforced=1;
 b->text_only_no_external_artifacts=1;b->hold=u;dc_sha256("cpp-route",9,b->generation);return AH_DONE;
}
static ah_status target(void *u,const ah_tool_reservation_view_v1 *,const dl_result_capture_route_bound *,const char *,void **hold,char hash[65]) {
 *hold=u;dc_sha256("cpp-target-fixture",18,hash);return AH_DONE;
}
static void release(void *u,void *hold) { assert(u==hold);++*static_cast<unsigned *>(u); }
static ah_status evaluate(void *,const json_object *j) { return std::strlen(json_object_to_json_string_ext(const_cast<json_object *>(j),JSON_C_TO_STRING_PLAIN))<16000?AH_DONE:AH_BUDGET; }
int main(int argc,char **argv) {
 static_assert(std::is_standard_layout<dl_result_capture_options>::value,"C layout");
 assert(argc==2);unsigned releases=0;dl_result_capture *c=nullptr;
 assert(dl_result_capture_open(nullptr,&c)==AH_FAILED&&!c);
 dl_result_capture_options o{};o.rootfd=open(argv[1],O_RDONLY|O_DIRECTORY);assert(o.rootfd>=0);
 dc_sha256("cpp-scope",9,o.scope);dc_sha256("cpp-run",7,o.run);dc_sha256("cpp-principal",13,o.principal);
 o.quota_bytes=1024*1024;o.quota_files=16;o.host.user=&releases;o.host.is_coordinator=coordinator;o.host.stop=stop;
 o.host.route_acquire=route;o.host.route_release=release;o.host.next_request_acquire=target;o.host.next_request_release=release;
 assert(dl_result_capture_open(&o,&c)==AH_DONE);
 auto *svc=dl_result_capture_service(c);assert(ah_tool_reservation_valid(svc));
 auto *row=json_tokener_parse("{\"role\":\"tool\",\"tool_call_id\":\"cpp-call\",\"content\":\"receipt\"}");assert(row);
 ah_tool_reservation_view_v1 v{};v.abi_version=1;v.struct_size=sizeof(v);v.session_id="cpp-session";v.call_id="cpp-call";v.name="owned-read";v.exact_arguments="{}";
 v.proposal_sequence_known=1;v.limits=ah_default_limits();v.paired_envelope=row;v.evaluate=evaluate;
 void *ticket=nullptr;char error[128],key[65];assert(svc->prepare(svc->user,&v,&ticket,error,sizeof(error))==AH_DONE&&ticket);
 assert(dl_result_capture_active_key(c,0,"cpp-call",key));ah_tool_reservation_return_v1 ret{AH_UNKNOWN,"C++ raw receipt",128};svc->returned(svc->user,ticket,&ret);
 dl_result_capture_source_pair pair{};std::memcpy(pair.key,key,65);pair.source_sequence=1;pair.transaction=5;pair.loop_pair=row;pair.canonical_pair=row;
 assert(dl_result_capture_save_check(c,5,&pair,1)==AH_DONE&&dl_result_capture_save_ack(c,5,&pair,1,1));
 ah_tool_reservation_finish_v1 finish{AH_RESERVATION_PAIRED_COMMITTED,AH_UNKNOWN,row,1};svc->finish(svc->user,ticket,&finish);
 dl_result_capture_cold_record cold{};assert(dl_result_capture_cold_read(c,key,&cold)==AH_DONE&&cold.replay_forbidden&&cold.raw_status==AH_UNKNOWN&&cold.raw_bytes==15);
 assert(releases==2&&dl_result_capture_close(c));assert(dl_result_capture_open(&o,&c)==AH_DONE);
 assert(dl_result_capture_cold_read(c,key,&cold)==AH_DONE&&cold.replay_forbidden);assert(dl_result_capture_close(c));
 json_object_put(row);close(o.rootfd);return 0;
}
