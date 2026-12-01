#define _POSIX_C_SOURCE 200809L
#include "dunlin/terminal_display.h"
#include <string.h>
#include <unistd.h>
/* Render untrusted text without terminal commands or bidi display overrides.
 * Keep ordinary multilingual text intact. Machine output is JSON encoded. */
void dc_terminal_display_n(FILE *file,const char *message,size_t n) {
    const unsigned char *p=(const unsigned char *)message;
    if(!isatty(fileno(file))) {fwrite(message,1,n,file); return;}
    for(size_t i=0;i<n;i++) {
        unsigned ch=p[i];
        if((ch<32 && ch!='\n' && ch!='\t') || ch==127) {
            fprintf(file,"\\x%02x",ch);
        } else if(ch==0xc2 && i+1<n && p[i+1]>=0x80 && p[i+1]<=0x9f) {
            fprintf(file,"\\u%04x",p[++i]);
        } else if(ch==0xe2 && i+2<n &&
            ((p[i+1]==0x80 && p[i+2]>=0xaa && p[i+2]<=0xae) ||
             (p[i+1]==0x81 && p[i+2]>=0xa6 && p[i+2]<=0xa9))) {
            unsigned cp=0x2000 | ((p[i+1]&63)<<6) | (p[i+2]&63);
            fprintf(file,"\\u%04x",cp); i+=2;
        } else fputc(ch,file);
    }
}
void dc_terminal_display(FILE *file,const char *message) {dc_terminal_display_n(file,message,strlen(message));}
