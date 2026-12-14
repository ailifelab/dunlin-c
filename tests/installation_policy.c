#define _POSIX_C_SOURCE 200809L
/* Real POSIX admission, with a non-executing receiver for approved dispatch.
 * No call to service.call, fork, exec or an installer is made by this test. */
#include <dunlin/compact/tools.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { const char *tool, *input; int denied; } policy_case;
static const policy_case cases[] = {
    {"shell", "brew install jq", 1},
    {"shell", "apt install jq", 1},
    {"shell", "apt-get install jq", 1},
    {"shell", "pip install pytest", 1},
    {"shell", "pip3 install pytest", 1},
    {"exec", "{\"executable\":\"/opt/homebrew/bin/brew\",\"argv\":[\"install\",\"jq\"]}", 1},
    {"exec", "{\"executable\":\"/usr/bin/apt\",\"argv\":[\"install\",\"jq\"]}", 1},
    {"exec", "{\"executable\":\"/usr/bin/apt-get\",\"argv\":[\"install\",\"jq\"]}", 1},
    {"exec", "{\"executable\":\"/usr/bin/pip\",\"argv\":[\"install\",\"pytest\"]}", 1},
    {"exec", "{\"executable\":\"/usr/bin/pip3\",\"argv\":[\"install\",\"pytest\"]}", 1},
    {"shell", "brew --verbose install jq", 1},
    {"shell", "apt-get -y install jq", 1},
    {"shell", "pip3 --disable-pip-version-check install --user pytest", 1},
    {"shell", "/usr/bin/env pip3 install pytest", 1},
    {"shell", "env LANG=C pip install pytest", 1},
    {"shell", "sudo apt-get install jq", 1},
    {"shell", "command brew install jq", 1},
    {"shell", "python3 -m pip install pytest", 1},
    {"shell", "command -v node; apt install nodejs", 1},
    {"shell", "true && brew install jq", 1},
    {"shell", "false || pip3 install pytest", 1},
    {"shell", "printf x | pip install pytest", 1},
    {"shell", "printf x\napt-get install jq", 1},
    {"exec", "{\"executable\":\"/usr/bin/env\",\"argv\":[\"pip3\",\"install\",\"pytest\"]}", 1},
    {"exec", "{\"executable\":\"/usr/bin/python3\",\"argv\":[\"-m\",\"pip\",\"install\",\"pytest\"]}", 1},
    {"exec", "{\"executable\":\"/bin/sh\",\"argv\":[\"-c\",\"brew install jq\"]}", 1},
    {"shell", "env -S 'pip3 install pytest'", 1},
    {"shell", "exec -a package-task brew install jq", 1},
    {"exec", "{\"executable\":\"/usr/bin/env\",\"argv\":[\"-S\",\"pip3 install pytest\"]}", 1},
    {"exec", "{\"executable\":\"/bin/bash\",\"argv\":[\"-c\",\"exec -a package-task brew install jq\"]}", 1},
    {"shell", "brew install jq > install.log 2>&1", 1},
    {"shell", "env -S pip3 install pytest", 1},
    {"shell", "env --split-string=pip3 install pytest", 1},
    {"exec", "{\"executable\":\"/usr/bin/env\",\"argv\":[\"-S\",\"pip3\",\"install\",\"pytest\"]}", 1},
    {"exec", "{\"executable\":\"/usr/bin/env\",\"argv\":[\"--split-string=pip3\",\"install\",\"pytest\"]}", 1},
    {"shell", "brew 2>/tmp/log install jq", 1},
    {"shell", "2>/tmp/log brew install jq", 1},
    {"shell", "brew 2>&1 install jq", 1},
    {"shell", "brew &>/tmp/log install jq", 1},
    {"shell", "env -S 'sh -c \"brew install jq\"'", 1},
    {"exec", "{\"executable\":\"/usr/bin/env\",\"argv\":[\"-S\",\"sh -c \\\"brew install jq\\\"\"]}", 1},
    {"shell", "echo 'brew install jq'", 0},
    {"shell", "printf '%s' \"apt-get install jq\"", 0},
    {"shell", "printf '%s' 'safe' > 'brew install jq'", 0},
    {"shell", "echo '2' >/tmp/log 'brew install jq'", 0},
    {"shell", "'2'>/tmp/log brew install jq", 0},
    {"shell", "env -S 'echo ok; brew install jq'", 0},
    {"shell", "env -S 'echo ok | pip install pytest'", 0},
    {"exec", "{\"executable\":\"/usr/bin/env\",\"argv\":[\"-S\",\"echo ok; brew install jq\"]}", 0},
    {"exec", "{\"executable\":\"/usr/bin/env\",\"argv\":[\"-S\",\"echo ok | pip install pytest\"]}", 0},
    {"exec", "{\"executable\":\"/bin/echo\",\"argv\":[\"2\",\">/tmp/log\",\"brew\",\"install\",\"jq\"]}", 0},
    {"shell", "brew --version", 0},
    {"shell", "brew list", 0},
    {"shell", "apt list --installed", 0},
    {"shell", "pip list", 0},
    {"shell", "pip3 --version", 0},
    {"exec", "{\"executable\":\"/bin/echo\",\"argv\":[\"pip\",\"install\",\"pytest\"]}", 0},
    {"exec", "{\"executable\":\"/bin/echo\",\"argv\":[\"brew install jq\"]}", 0},
    {"exec", "{\"executable\":\"/usr/bin/pip3\",\"argv\":[\"list\"]}", 0},
    {"exec", "{\"executable\":\"/opt/homebrew/bin/brew\",\"argv\":[\"--version\"]}", 0},
};
static unsigned received;
static uint64_t now(void *user) { (void)user; return 1; }
static ah_status receive(void *user,int fd,const char *operation,const char *const argv[],
                         int shell,const ah_hooks *hooks,size_t limit,unsigned timeout,char **out) {
    (void)user; (void)shell;
    struct stat st;
    assert(!fstat(fd,&st) && S_ISDIR(st.st_mode));
    assert(strlen(operation)==64 && argv && argv[0] && hooks && limit==8192 && timeout==1000);
    received++;
    *out=strdup("injected executor only; nothing launched"); assert(*out);
    return AH_DONE;
}
static int hint(const char *message) {
    return message && strstr(message,"Automatic package installation") &&
        strstr(message,"ask the user before arranging installation");
}
int main(int argc,char **argv) {
    int admission_only=argc==2 && !strcmp(argv[1],"--admission-only");
    if(argc!=1 && !admission_only) { fprintf(stderr,"usage: %s [--admission-only]\n",argv[0]);return 2; }
    char directory[4096];
    const char *tmp=getenv("TMPDIR");
    assert(snprintf(directory,sizeof directory,"%s/installation-policy-XXXXXX",tmp?tmp:"/tmp")<(int)sizeof directory);
    assert(mkdtemp(directory));
    ah_tool_service service={0};assert(!ah_linux_tools(&service,directory));
    assert(!ah_linux_tool_enable(&service,"shell",1));
    const ah_hooks hooks={.now_ms=now};
    const char *operation="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    unsigned failures=0;
    /* Baseline uses only the ten direct admissions, never the process route. */
    char long_command[4096]="printf '%s'";
    for(size_t i=0;i<300;i++)strcat(long_command," ordinary");
    strcat(long_command," 'brew install jq'");
    const policy_case long_case={"shell",long_command,0};
    size_t count=admission_only?10:sizeof cases/sizeof *cases+1;
    for(size_t i=0;i<count;i++) {
        const policy_case *c=i<sizeof cases/sizeof *cases?&cases[i]:&long_case;
        struct json_object *args;
        if(!strcmp(c->tool,"shell")) {
            args=json_object_new_object();assert(args);
            assert(!json_object_object_add(args,"command",json_object_new_string(c->input)));
        } else { args=json_tokener_parse(c->input);assert(args); }
        int approval=-1,effect=-1;char error[512]="";
        ah_status status=service.check(service.ctx,c->tool,args,&approval,&effect,error,sizeof error);
#ifdef __APPLE__
        /* v2 macOS installs reach host-effect approval; sudo stays a hard
         * refusal. This receiver is an explicitly authorized fixture only. */
        int hard=!strcmp(c->input,"sudo apt-get install jq");
        int ok=hard?status==AH_DENIED&&strstr(error,"Forbidden")!=NULL:
            status==AH_DONE&&(!c->denied||(approval==1&&effect==1));
#else
        int ok=c->denied ? status==AH_DENIED && hint(error) : status==AH_DONE;
#endif
        printf("%s admission %s %s status=%s hint=%s\n",ok?"PASS":"FAIL",c->tool,c->input,ah_status_name(status),error);
        failures+=!ok;
        if(!admission_only) {
            unsigned before=received;char *out=NULL;
            status=ah_posix_approved_process(&service,operation,c->tool,args,&hooks,8192,1000,receive,NULL,&out);
#ifdef __APPLE__
            ok=hard?status==AH_DENIED&&received==before&&out&&strstr(out,"Forbidden")!=NULL:
                status==AH_DONE&&received==before+1;
#else
            ok=c->denied ? status==AH_DENIED && received==before && hint(out) : status==AH_DONE && received==before+1;
#endif
            printf("%s approved route %s status=%s executor_delta=%u\n",ok?"PASS":"FAIL",c->input,ah_status_name(status),received-before);
            failures+=!ok;free(out);
        }
        json_object_put(args);
    }
    ah_linux_tools_close(&service);assert(!rmdir(directory));
    printf("%s installation policy: cases=%zu failures=%u injected_calls=%u actual_processes=0\n",failures?"FAIL":"PASS",count,failures,received);
    return failures?EXIT_FAILURE:EXIT_SUCCESS;
}
