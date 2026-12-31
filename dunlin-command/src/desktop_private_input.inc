/* 密钥的输入通道与普通 --stdin、历史和 JSON 输出分离。仅在可恢复原终端
 * 状态的独占命令阶段同步使用，进入身份及写租约之前完成。 */
#include <termios.h>
#include <signal.h>
static void cli_clear_private(void *data,size_t size){
    volatile unsigned char *p=data;
    while(size--)*p++=0;
}
static void cli_free_private(char *data){
    if(data){cli_clear_private(data,strlen(data));free(data);}
}
static volatile sig_atomic_t cli_secret_stopped;
static void cli_secret_interrupt(int sig){(void)sig;cli_secret_stopped=1;}
static int cli_set_termios(int fd,const struct termios *settings){
    int rc;do{rc=tcsetattr(fd,TCSAFLUSH,settings);}while(rc<0&&errno==EINTR);
    return rc==0;
}
/* 逐字节读取避免终端的规范行长度剪掉较长令牌。回车提交，退格删除，
 * Ctrl-C、Ctrl-D 或信号一律放弃，不让截断的密钥成为新的有效版本。 */
static char *cli_secret_input(const char *prompt){
    const int fd=STDIN_FILENO,signals[]={SIGINT,SIGHUP,SIGQUIT,SIGTERM,SIGTSTP,SIGPIPE};
    struct sigaction old[sizeof signals/sizeof *signals],change={0};
    struct termios before;
    if(!isatty(fd)||!isatty(STDERR_FILENO)||tcgetattr(fd,&before))return NULL;
    char *value=calloc(16385,1);
    if(!value)return NULL;
    struct termios hidden=before;
    hidden.c_lflag&=~(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
    hidden.c_iflag&=~(IXON|IXOFF|ISTRIP|IGNCR);
    hidden.c_cc[VMIN]=1;hidden.c_cc[VTIME]=0;
    change.sa_handler=cli_secret_interrupt;sigemptyset(&change.sa_mask);
    cli_secret_stopped=0;
    size_t installed=0,n=0;
    int complete=0;
    for(;installed<sizeof signals/sizeof *signals;installed++)
        if(sigaction(signals[installed],&change,&old[installed]))goto done;
    if(!cli_set_termios(fd,&hidden))goto done;
    if(fputs(prompt,stderr)>=0&&!fflush(stderr)){
        while(!cli_secret_stopped){
            unsigned char c=0;
            struct pollfd entry={fd,POLLIN,0};
            int ready=poll(&entry,1,200);
            if(ready<0||(ready&&!(entry.revents&POLLIN)))break;
            if(!ready)continue;
            if(read(fd,&c,1)!=1)break;
            if(c=='\r'||c=='\n'){complete=n>0;break;}
            if(c==127||c==8){if(n)value[--n]=0;continue;}
            if(c<33||c>126||n==16384)break;
            value[n++]=(char)c;
        }
    }
    if(!cli_set_termios(fd,&before))complete=0;
    fputc('\n',stderr);fflush(stderr);
done:
    while(installed){installed--;sigaction(signals[installed],&old[installed],NULL);}
    if(complete&&!cli_secret_stopped)return value;
    cli_clear_private(value,16385);free(value);return NULL;
}
