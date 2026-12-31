/* 检查大段常规文本、最坏转义、空字符和精确边界，沿用原有总量上限。 */
#include "../desktop/target_envelope.c"
#include <assert.h>
int main(void){
 const size_t n=3015679;
 char *text=malloc(n+1);assert(text);memset(text,'x',n);text[n]=0;
 size_t room=16777216;
 assert(bounded_text(text,n,&room));
 assert(room==16777216-n-2);
 memset(text,1,n);room=16777216;
 assert(!bounded_text(text,n,&room));
 room=10;assert(!bounded_text("a\0x",3,&room));
 room=10;assert(bounded_text("a\"/\\b",5,&room)&&room==0);
 room=9;assert(!bounded_text("a\"/\\b",5,&room));
 free(text);puts("PASS large ASCII, control bytes, NUL, quote and slash limits");
}
