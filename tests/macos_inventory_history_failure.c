#define _DARWIN_C_SOURCE
/* Actual canonical desktop loader; inject only JSON decoding failure. */
#define dunlin_json_parse history_parse
#include "../desktop/desktop.c"
#undef dunlin_json_parse
#include <assert.h>
extern struct json_object *dunlin_json_parse(const char *,size_t);
static int reject_newest;
struct json_object *history_parse(const char *raw,size_t size){
 if(reject_newest&&strstr(raw,"\"available\":false")){reject_newest=0;return NULL;}
 return dunlin_json_parse(raw,size);
}
int main(int argc,char **argv){
 assert(argc==2);char path[4096];assert(snprintf(path,sizeof path,"%s/inventory-history.sqlite",argv[1])<(int)sizeof path);
 dc_store owner={0};assert(sqlite3_open(path,&owner.db)==SQLITE_OK);
 assert(sqlite3_exec(owner.db,"CREATE TABLE tool_records(id INTEGER PRIMARY KEY,chat TEXT,name TEXT,stage TEXT,outcome TEXT,historical INTEGER,result_sequence INTEGER,result TEXT)",NULL,NULL,NULL)==SQLITE_OK);
 const char *sql="INSERT INTO tool_records VALUES(1,'owned','inspect_environment','committed','completed',0,1,'{\"programs\":[{\"name\":\"node\",\"path\":\"/older/node\",\"available\":true}]}'),(2,'owned','inspect_environment','committed','completed',0,2,'{\"programs\":[{\"name\":\"node\",\"path\":\"\",\"available\":false}]}')";
 assert(sqlite3_exec(owner.db,sql,NULL,NULL,NULL)==SQLITE_OK);
 lease l={.store=&owner,.id="owned"};
 J *programs=settled_inventory_programs(&l);assert(programs&&json_object_array_length(programs)==1);
 assert(!json_object_get_boolean(get(json_object_array_get_idx(programs,0),"available")));json_object_put(programs);
 reject_newest=1;programs=settled_inventory_programs(&l);assert(!reject_newest);
 if(programs){fprintf(stderr,"FAIL newest decode fault restored stale provenance: %s\n",json_object_to_json_string(programs));json_object_put(programs);return 1;}
 assert(sqlite3_exec(owner.db,"UPDATE tool_records SET result='{\"programs\":{}}' WHERE id=2",NULL,NULL,NULL)==SQLITE_OK);
 assert(!settled_inventory_programs(&l));
 assert(sqlite3_exec(owner.db,"UPDATE tool_records SET result='{\"programs\":[{\"name\":\"node\",\"path\":\"/new/node\",\"available\":\"yes\"}]}' WHERE id=2",NULL,NULL,NULL)==SQLITE_OK);
 assert(!settled_inventory_programs(&l));
 l.id="another-chat";programs=settled_inventory_programs(&l);assert(programs&&json_object_array_length(programs)==0);json_object_put(programs);
 assert(sqlite3_close(owner.db)==SQLITE_OK);assert(!unlink(path));
 puts("PASS actual SQLite/canonical historical loader: newest decode/type faults do not resurrect older executable provenance; latest unavailable and chat isolation preserved. Callee fault, no model/process acceptance.");
}
