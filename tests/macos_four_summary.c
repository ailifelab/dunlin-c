#define main original_grounding_main
#include "macos_grounded_summary.c"
#undef main
int main(void){
 J *src=json_object_new_array(),*row=json_object_new_object();
 gs_add(row,"role",json_object_new_string("tool"));
 gs_add(row,"content",json_object_new_string("利润=1.25\n成本=90.50\n{\"业务\":{\"利润\":-23.50}}"));
 gs_push(src,row);
 test(src,"{\"facts\":[{\"label\":\"利润\",\"value\":\"90.50\"}]}",0,1,1);
 test(src,"{\"facts\":[{\"label\":\"利润\",\"value\":\"-23.50\"}]}",1,0,0);
 test(src,"{\"facts\":[{\"label\":\"利润\",\"value\":\"23.50\"}]}",0,1,1);
 char longText[5000];memset(longText,'x',sizeof longText);
 memcpy(longText+2200,"\n净收益：-0003.1400\n",strlen("\n净收益：-0003.1400\n"));
 longText[4999]=0;
 gs_add(row,"content",json_object_new_string(longText));
 unsigned kept,dropped;int fallback;
 char *raw=grounded_summary(src,NULL,&kept,&dropped,&fallback);
 assert(raw&&strstr(raw,"净收益：-0003.1400")&&fallback);free(raw);
 test(src,NULL,0,1,1);
 gs_add(row,"content",json_object_new_string("A=1\nB=2\nC=3\nD=4\nE=5\nF=6\nG=7\nH=8\nI=9\nJ=10\nK=11\n"));
 raw=grounded_summary(src,"{\"facts\":[{\"label\":\"A\",\"value\":\"1\"}]}",&kept,&dropped,&fallback);
 assert(raw&&strstr(raw,"K=11"));free(raw);
 json_object_put(src);return original_grounding_main();
}
