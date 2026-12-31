/* Optional private reverse channel. Only the thread already waiting for this
 * worker can admit a callback; child code cannot invoke arbitrary native APIs. */
/* A NULL result acknowledges a wake. Consume the owned result, if any. */
static const char *native_reply(dc_worker *w, J *sequence, J *result,
                                uint64_t deadline, const dc_hooks *hooks)
{
    J *response = json_object_new_object();
    const char *protocol = result ? "dunlin.native.reply" : "dunlin.native.ready";
    const char *error = "out_of_memory";
    if (response && put(response, "protocol", json_object_new_string(protocol)) &&
        put(response, "major", json_object_new_int(1)) &&
        put(response, "nonce", json_object_new_string(w->nonce)) &&
        put(response, "sequence", json_object_get(sequence)) &&
        put(response, "rpcId", json_object_new_int64((int64_t)w->seq)) &&
        (!result || put(response, "result", json_object_get(result)))) {
        const char *raw = json_object_to_json_string_ext(response, JSON_C_TO_STRING_PLAIN);
        if (raw) {
            size_t length = strlen(raw);
            error = length < FRAME_LIMIT ?
                send_line(w, w->native_socket, raw, length, deadline, hooks, NULL) :
                "native_frame_exceeds_limit";
        }
    }
    json_object_put(result);
    json_object_put(response);
    return error;
}

static const char *native_read(dc_worker *w,uint64_t deadline,const dc_hooks *hooks){
 if(!w->native_active)
  return check_idle(w->native_socket,"native_callback_outside_call","native_channel_disconnected");
 if(!w->reverse.data)return "native_callback_outside_call";
 for(;;){
  const char *budget=wait_budget(deadline,hooks,NULL);if(budget)return budget;
  J *request=NULL;
  if(!take_frame(&w->reverse,&request)){
   if(w->reverse.used>=FRAME_LIMIT)return "native_frame_exceeds_limit";
   ssize_t n=frame_read(&w->reverse,w->native_socket);
   if(n<0&&errno==EINTR)continue;
   if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return NULL;
   if(n<0&&errno==ENOMEM)return "out_of_memory";
   if(n<=0)return "native_channel_disconnected";
   continue;
  }
  const char *method=str(request,"method");J *major=get(request,"major"),*sequence=get(request,"sequence"),*rpc=get(request,"rpcId");
  int wake=eq(str(request,"protocol"),"dunlin.native.wake");
  int valid=(wake||eq(str(request,"protocol"),"dunlin.native.call"))&&json_object_is_type(major,json_type_int)&&json_object_get_int(major)==1&&eq(str(request,"nonce"),w->nonce)&&json_object_is_type(sequence,json_type_int)&&json_object_get_int64(sequence)>0&&w->native_seq<INT64_MAX&&json_object_get_int64(sequence)==(int64_t)(w->native_seq+1)&&json_object_is_type(rpc,json_type_int)&&json_object_get_int64(rpc)==(wake?0:(int64_t)w->seq)&&(wake||(method&&*method&&strlen(method)<=128&&strspn(method,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==strlen(method)&&json_object_is_type(get(request,"arguments"),json_type_object)));
  if(!valid){json_object_put(request);return "native_request_mismatch";}
  budget=wait_budget(deadline,hooks,NULL);if(budget){json_object_put(request);return budget;}
  if(++w->native_count>128){json_object_put(request);return "native_callback_limit";}w->native_seq++;
  if(wake){
   /* A suspended SDK continuation can wake at an async boundary. It waits
    * for this next C request and learns its RPC id before sending an actual
    * admission. Waking never dispatches a native method or grants authority. */
   const char *error=native_reply(w,sequence,NULL,deadline,hooks);
   json_object_put(request);
   if(error)return error;
   continue;
  }
  const char *raw=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
  if(!raw){json_object_put(request);return "out_of_memory";}
  char *result=resource_read_method(method)?resource_request(w,method,get(request,"arguments")):w->native_fn?w->native_fn(w->native_user,raw,hooks):reply(0,"native_callback_unavailable",NULL,"not_started");
  size_t size=result?strnlen(result,FRAME_LIMIT-512):0;
  J *value=size&&size<FRAME_LIMIT-512?dunlin_json_parse(result,size):NULL;free(result);
  if(!json_object_is_type(value,json_type_object)){json_object_put(value);json_object_put(request);return "native_callback_invalid_result";}
  const char *error=native_reply(w,sequence,value,deadline,hooks);
  json_object_put(request);
  if(error)return error;
  if(!w->reverse.used)return NULL;
 }
}
