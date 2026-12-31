/* 只在单独编译的 session.c 上替换序列化和 fsync 入口，真实文件、目录、
 * 改名及 Loop 全部走原实现。原四线程等待、回执丢失及恢复断言保持原样。 */
#define main original_agent_contracts_main
#include "agent_contracts.c"
#undef main
#include <errno.h>
#include <sys/stat.h>

enum fault {
    DELAY_FILE, FAIL_FILE, FAIL_DIRECTORY, VETO, CANCEL_SAVE, EXPIRE_SAVE,
    REVOKE, CLIP, ROLLING, REFILL_ERROR, CREATE_ERROR, RESUME
};
static enum fault fault;
static int target;
static unsigned injected,creates;
static atomic_uint entered;

const char *agent_barrier_encode(J *state,int flags)
{
    J *reads=field(state,"parallel_reads");
    target=field(reads,"r1")&&field(reads,"r2")&&field(reads,"r3")&&!field(reads,"r4");
    return json_object_to_json_string_ext(state,flags);
}

int agent_barrier_fsync(int fd)
{
    struct stat st;
    CHECK(!fstat(fd,&st));
    if(target&&(fault==DELAY_FILE||fault==FAIL_FILE||fault==FAIL_DIRECTORY||fault==REFILL_ERROR)
       &&!!S_ISDIR(st.st_mode)==(fault==FAIL_DIRECTORY)) {
        ++injected;
        if(fault==DELAY_FILE) {
            struct timespec left={.tv_sec=2,.tv_nsec=250000000};
            fprintf(stderr,"inject r3 file fsync delay_ms=2250\n");
            while(nanosleep(&left,&left))CHECK(errno==EINTR);
        } else {
            fprintf(stderr,"inject r3 %s fsync EIO\n",S_ISDIR(st.st_mode)?"directory":"file");
            errno=EIO;
            return -1;
        }
    }
    return fsync(fd);
}

/* 故障仅在另编的 Loop 对象中替换 pthread_create。其余线程实际启动并回收。 */
int agent_barrier_create(pthread_t *thread,const pthread_attr_t *attrs,void *(*body)(void *),void *job)
{
    if(++creates==3&&fault==CREATE_ERROR) {
        const struct timespec pause={.tv_nsec=1000000};
        while(atomic_load(&entered)!=3)nanosleep(&pause,NULL);
        ++injected;
        fprintf(stderr,"inject third pthread_create EAGAIN\n");
        return EAGAIN;
    }
    return pthread_create(thread,attrs,body,job);
}

static const char *const ids[]={"r1","r2","r3","r4","put-1"};
#define READ_SLOT(N) "{\"id\":\"r" #N "\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"slot\\\":" #N "}\"}}"
static const step proposal={.user="batch",.users=1,.response=
    "{\"role\":\"assistant\",\"tool_calls\":["
    READ_SLOT(1) "," READ_SLOT(2) "," READ_SLOT(3) "," READ_SLOT(4) ","
    "{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"};

typedef struct {
    fixture *f;
    pthread_t owner;
    unsigned first,votes,returned,finalized,groups,closed;
    int revoked;
} probe;

static int probe_save(void *user,J *state)
{
    lease *l=user;
    /* 原夹具要求宿主保存总是成功。这里把底层真实错误原样返回给 Loop。 */
    if(field(state,"parallel_reads"))return l->owner->disk.save(l->inner,state);
    return save_session(user,state);
}

static int slot_of(J *args)
{
    int slot=json_object_get_int(field(args,"slot"));
    CHECK(slot>=1&&slot<=4);
    return slot;
}
static ah_status probe_check(void *ctx,const char *name,J *args,int *approval,int *effect,char *error,size_t size)
{
    probe *p=ctx;
    CHECK(pthread_equal(pthread_self(),p->owner));
    if(!equal(name,"get"))return check_tool(p->f,name,args,approval,effect,error,size);
    *approval=*effect=p->revoked&&slot_of(args)==1;
    return AH_DONE;
}
static int probe_readonly(void *ctx,const ah_tool_service *tools,const char *name,const J *args)
{
    probe *p=ctx;
    (void)args;
    CHECK(pthread_equal(pthread_self(),p->owner)&&tools==&p->f->tools);
    return equal(name,"get");
}
static void probe_event(void *user,const char *type,const char *id,size_t size)
{
    fixture *f=user;
    probe *p=f->parallel_test;
    observe(f,type,id,size);
    if(!equal(type,"tool.pre_execute"))return;
    if(equal(id,"r3")) {
        if(fault==CANCEL_SAVE)f->cancel=1;
        if(fault==EXPIRE_SAVE)f->milliseconds=f->limits.task_timeout_ms;
        if(fault==REVOKE)p->revoked=1;
    }
    if(fault==CLIP&&equal(id,"r4"))f->milliseconds=f->limits.task_timeout_ms-40;
}
static ah_status probe_admit(void *ctx,const char *id,const char *name,const J *args,char *error,size_t size)
{
    probe *p=ctx;
    CHECK(pthread_equal(pthread_self(),p->owner)&&equal(name,"get")&&args);
    CHECK(p->groups==1&&!p->closed&&p->first+p->votes<4&&equal(id,ids[p->first+p->votes]));
    if(++p->votes==3&&fault==VETO) {
        snprintf(error,size,"third vote denied");
        return AH_DENIED;
    }
    return AH_DONE;
}
static void probe_returned(void *ctx,const char *id,ah_status status,const char *out,const uint64_t *elapsed)
{
    probe *p=ctx;
    CHECK(pthread_equal(pthread_self(),p->owner)&&!p->closed);
    CHECK(p->first+p->returned<4&&equal(id,ids[p->first+p->returned++]));
    if(fault!=CREATE_ERROR&&fault!=REFILL_ERROR)CHECK(elapsed&&status==AH_DONE&&equal(out,id));
}
static void probe_finalized(void *ctx,const char *id)
{
    probe *p=ctx;
    CHECK(pthread_equal(pthread_self(),p->owner)&&!p->closed);
    CHECK(p->finalized<p->returned&&equal(id,ids[p->first+p->finalized++]));
}
static ah_status probe_begin(void *ctx,const ah_hooks *hooks,unsigned timeout)
{
    probe *p=ctx;
    CHECK(pthread_equal(pthread_self(),p->owner)&&hooks&&timeout&&!p->groups++);
    return AH_DONE;
}
static void probe_end(void *ctx)
{
    probe *p=ctx;
    CHECK(pthread_equal(pthread_self(),p->owner)&&p->groups==1&&!p->closed++);
    audit(p->f,"probe.end","reads");
}
static ah_status probe_body(void *ctx,const char *name,J *args,const ah_hooks *hooks,
                            size_t cap,unsigned timeout,char **out)
{
    probe *p=ctx;
    int slot=slot_of(args);
    CHECK(!pthread_equal(pthread_self(),p->owner)&&equal(name,"get")&&cap&&timeout);
    CHECK(!hooks->approve&&!hooks->event&&hooks->cancelled&&hooks->now_ms);
    CHECK(!p->closed&&p->groups==1);
    if(fault==CLIP)CHECK(timeout==40);
    J *state=NULL;
    CHECK(ah_session_read_snapshot(&p->f->disk,"barrier",&state)==AH_DONE&&state);
    J *reads=field(state,"parallel_reads");
    CHECK(json_object_get_int(field(reads,ids[slot-1]))>0&&!field(state,"pending"));
    if(fault==ROLLING||fault==REFILL_ERROR) {
        if(slot<3)CHECK(!field(reads,"r3")&&!field(reads,"r4"));
    } else CHECK(field(reads,"r4"));
    json_object_put(state);
    unsigned bit=1u<<(slot-1);
    CHECK(!(atomic_fetch_or(&entered,bit)&bit));
    /* 首项留在执行中，第二项让出容量后才能补第三项。失败必须唤停首项。 */
    if((slot<=2&&(fault==ROLLING||fault==REFILL_ERROR))||fault==CREATE_ERROR) {
        const struct timespec pause={.tv_nsec=1000000};
        while(!hooks->cancelled(hooks->user)) {
            if(fault!=CREATE_ERROR&&slot==2&&(atomic_load(&entered)&1))break;
            if(fault==ROLLING&&slot==1&&(atomic_load(&entered)&4))break;
            nanosleep(&pause,NULL);
        }
    }
    *out=strdup(ids[slot-1]);
    CHECK(*out);
    return AH_DONE;
}

static void exercise(enum fault which,const char *label,ah_status expected,unsigned votes,unsigned bodies)
{
    const ak_plugin plugin=SERVICE("tools.parallel");
    fixture f;
    begin_fixture(&f,label);
    f.limits.tool_timeout_ms=100;
    f.allow=0;
    script(&f,&proposal,1);
    unsigned attempts=0;
    for(int resume=0;resume<2;resume++) {
        fault=resume?RESUME:which;
        injected=creates=0;
        atomic_store(&entered,0);
        unsigned first=resume&&which==REFILL_ERROR?2:0;
        probe p={.f=&f,.owner=pthread_self(),.first=first};
        f.parallel_test=&p;
        f.observer.event=probe_event;
        f.sessions.service.save=probe_save;
        f.tools=(ah_tool_service){&p,parallel_schema,probe_check,probe_body};
        const ah_parallel_tool_audit_v1 audit_api={&p,probe_admit,probe_returned,probe_finalized};
        /* 容量 64 时只有四个读，后面的写必须截断窗口，不能等满或一并准入。 */
        unsigned capacity=which==ROLLING||which==REFILL_ERROR?2u:which==CLIP?64u:4u;
        const ah_parallel_tools_v1 options={
            .user=&p,.readonly=probe_readonly,.capacity=capacity,
            .audit=&audit_api,.begin_group=probe_begin,.end_group=probe_end
        };
        binding adapter={"tools.parallel",&options};
        CHECK(ak_install(f.kernel,&plugin,&adapter,NULL)==AK_OK);
        turn(&f,"barrier",resume?NULL:"batch",resume?AH_DENIED:expected,
             fault==VETO?"third vote denied":NULL);
        CHECK(f.requests==1&&!f.writes&&p.groups==1&&p.closed==1);
        CHECK(p.votes==(resume?4-first:votes));
        CHECK(atomic_load(&entered)==(resume?(first?12:15):bodies));
        CHECK(p.returned==p.finalized&&p.finalized==creates-(fault==CREATE_ERROR));
        CHECK(injected==(fault==FAIL_FILE||fault==FAIL_DIRECTORY||fault==REFILL_ERROR||fault==CREATE_ERROR));
        J *state=checkpoint(&f,"barrier"),*rows=field(state,"messages"),*reads=field(state,"parallel_reads");
        CHECK(!field(state,"pending"));
        printf("OBSERVED %s resume=%d votes=%u bodies=0x%x paired=%u approvals=%u writes=%u reads=%s\n",
               label,resume,p.votes,atomic_load(&entered),p.finalized,f.approvals,f.writes,
               reads?json_object_to_json_string_ext(reads,JSON_C_TO_STRING_PLAIN):"none");
        if(fault==FAIL_FILE||fault==FAIL_DIRECTORY) {
            attempts=fault==FAIL_FILE?2:3;
            CHECK(json_object_get_int(field(state,"version"))==4&&json_object_array_length(rows)==2);
            CHECK(reads&&(unsigned)json_object_object_length(reads)==attempts);
            for(unsigned i=0;i<attempts;i++)CHECK(json_object_get_int(field(reads,ids[i]))==1);
            CHECK(!f.approvals&&!occurrences(&f,"tool.start"));
            json_object_put(state);
            restart_app(&f);
            continue;
        }
        CHECK(!reads);
        if(fault==REFILL_ERROR) {
            CHECK(!f.approvals&&json_object_array_length(rows)==4&&json_object_get_boolean(field(state,"active")));
            CHECK(equal(string(json_object_array_get_idx(rows,2),"content"),"r1"));
            CHECK(equal(string(json_object_array_get_idx(rows,3),"content"),"r2"));
            json_object_put(state);
            restart_app(&f);
            continue;
        }
        CHECK(!json_object_get_boolean(field(state,"active"))&&json_object_array_length(rows)==7);
        for(unsigned i=0;i<5;i++) {
            J *row=json_object_array_get_idx(rows,i+2);
            CHECK(equal(string(row,"tool_call_id"),ids[i]));
            if(i<first+p.finalized) {
                CHECK(equal(string(row,"content"),ids[i]));
                CHECK(json_object_get_int(field(row,"_dunlin_execution_attempt"))==(i<attempts?2:1));
            }
        }
        if(first+p.finalized==4&&expected!=AH_BUDGET) {
            CHECK(f.approvals==1&&locate(&f,"probe.end","reads")<locate(&f,"approve","{\"value\":7}"));
            CHECK(locate(&f,"tool.result","r4")<locate(&f,"probe.end","reads"));
        } else CHECK(!f.approvals);
        if(fault==VETO||fault==CANCEL_SAVE||fault==EXPIRE_SAVE)CHECK(!occurrences(&f,"tool.start"));
        json_object_put(state);
        unsigned before=f.approvals;
        restart_app(&f);
        f.cancel=0;
        turn(&f,"barrier",NULL,resume?AH_DENIED:expected,NULL);
        CHECK(f.requests==1&&f.approvals==before&&!f.writes&&!f.calls&&!occurrences(&f,"tool.start"));
        end_fixture(&f);
        return;
    }
    CHECK(0);
}

int main(int argc,char **argv)
{
    CHECK(argc==1||(argc==2&&equal(argv[1],"--faults-only")));
    /* 仅作整个测试进程的死锁保护，原有四方会合仍用各自两秒的绝对截止时间。 */
    alarm(60);
    setvbuf(stdout,NULL,_IONBF,0);
    if(argc==1) {
        fault=DELAY_FILE;
        parallel_failure_limit();
        CHECK(injected==2);
        puts("PASS both original two-second barriers with 2250 ms r3 fsync delay");
    }
    exercise(FAIL_FILE,"file fsync failure",AH_FAILED,3,0);
    exercise(FAIL_DIRECTORY,"directory fsync failure",AH_FAILED,3,0);
    exercise(VETO,"third admission veto",AH_DENIED,3,0);
    exercise(CANCEL_SAVE,"cancel at third admission",AH_CANCELLED,3,0);
    exercise(EXPIRE_SAVE,"deadline at third admission",AH_TIMEOUT,3,0);
    exercise(REVOKE,"first slot now requires approval",AH_FAILED,4,0);
#ifdef __APPLE__
    /* macOS 在效果审批前还会检查完整的执行窗口，剩余 40 ms 仅够发读。 */
    exercise(CLIP,"remaining budget after final save",AH_BUDGET,4,15);
#else
    exercise(CLIP,"remaining budget after final save",AH_DENIED,4,15);
#endif
    exercise(ROLLING,"free slot reused before first returns",AH_DENIED,4,15);
    exercise(REFILL_ERROR,"failed refill cannot leak into earlier results",AH_FAILED,3,3);
    exercise(CREATE_ERROR,"third worker unavailable drains two active bodies",AH_FAILED,4,3);
    alarm(0);
    return 0;
}
