#include "../desktop/web_charset.h"
#include "../desktop/web_html.h"
#include "../dunlin-compact/platform/http_get.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void decode(char *bytes, size_t size, const char *charset, size_t cap,
                   int raw_truncated, const char *expected, int expected_truncated) {
    int truncated=raw_truncated;
    char *result=dc_web_decode_text(bytes,size,charset,cap,&truncated);
    if(expected) {
        assert(result && !strcmp(result,expected));
        assert(truncated==expected_truncated);
    } else assert(!result);
    free(result);
}

int main(int argc,char **argv) {
    char latin[]="caf\xe9 \x80";
    decode(latin,sizeof latin-1,"ISO-8859-1",64,0,"caf\xc3\xa9 \xe2\x82\xac",0);
    decode(latin,sizeof latin-1,"windows-1252",4,0,"caf",1);
    decode(latin,sizeof latin-1,"",64,0,NULL,0);
    decode(latin,sizeof latin-1,"not-a-charset",64,0,NULL,0);
    decode(latin,sizeof latin-1,"UTF-8//IGNORE",64,0,NULL,0);
    char chinese[]="\xd6\xd0\xce\xc4";
    decode(chinese,sizeof chinese-1,"GB18030",64,0,"\xe4\xb8\xad\xe6\x96\x87",0);
    decode(chinese,3,"GB18030",64,1,"\xe4\xb8\xad",1);
    decode(chinese,3,"GB18030",64,0,NULL,0);
    char utf16[]="\xfe\xff\x00\x41\x4e\x2d";
    decode(utf16,sizeof utf16-1,"utf-16",64,0,"A\xe4\xb8\xad",0);
    char utf8[]="\xef\xbb\xbf\xe4\xb8\xad";
    decode(utf8,sizeof utf8-1,"UTF-8",64,0,"\xe4\xb8\xad",0);
    decode(utf8,sizeof utf8-2,"",64,1,"",1);
    char nul[]="a\0b";
    decode(nul,sizeof nul-1,"UTF-8",64,0,NULL,0);

    if(argc==2) {
        ah_https_response response;
        char *body=NULL;
        ah_status status=ah_https_fetch(argv[1],NULL,100000,10000,&response,&body);
        if(status!=AH_DONE) fprintf(stderr,"web fixture failed: %d %s\n",status,body?body:"");
        assert(status==AH_DONE&&body&&response.status_code==200&&response.html);
        assert(!strcmp(response.charset,"windows-1252")&&memchr(body,0xe9,response.body_bytes));
        char *utf8_body=dc_web_decode_text(body,response.body_bytes,response.charset,100000,&response.truncated);
        assert(utf8_body && strstr(utf8_body,"Caf\xc3\xa9"));
        int clipped=0;
        char *projected=dc_web_html_markdown(utf8_body,argv[1],100000,&clipped);
        assert(projected&&strstr(projected,"Caf\xc3\xa9")&&!clipped&&!response.truncated);
        free(projected);
        free(utf8_body);
        free(body);
        puts("PASS actual declared windows-1252 HTTPS headers, raw bytes, UTF-8 and HTML projection");
    }
    puts("PASS charset aliases, additional encodings, strict text and raw/decoded bounds");
}
