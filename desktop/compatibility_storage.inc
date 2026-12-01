/* Plan records contain only digests. Nullable values in the private checkpoint
 * distinguish an absent row from a plugin that stored an empty JSON object. */
#define COMPAT_STORAGE_KEYS \
 "SELECT DISTINCT json_extract(j.value,'$.source') AS source," \
 " json_extract(j.value,'$.package') AS package FROM json_each(?1) j"

static int compat_storage_schema(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT count(*) FROM pragma_table_info('compatibility_storage_snapshots')"
   " WHERE name IN('writer_digest','data_schema','data_sha256')");
 int columns=q&&sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int(q,0):-1;
 sqlite3_finalize(q);
 if(columns==3)return 1;
 if(columns!=0||!sql(s,"BEGIN IMMEDIATE"))return 0;
 int ok=sql(s,"ALTER TABLE compatibility_storage_snapshots ADD COLUMN writer_digest TEXT;"
   "ALTER TABLE compatibility_storage_snapshots ADD COLUMN data_schema TEXT;"
   "ALTER TABLE compatibility_storage_snapshots ADD COLUMN data_sha256 TEXT;")&&sql(s,"COMMIT");
 if(!ok)sql(s,"ROLLBACK");
 return ok;
}

static int compat_storage_provenance(sqlite3_stmt *q,J *row,const char *digest){
 static const char *const fields[]={"writerDigest","dataSchema","dataSha256"};
 const char *values[3]={0};
 for(size_t i=0;i<sizeof fields/sizeof *fields;i++){
  int column=3+(int)i,type=sqlite3_column_type(q,column);
  if(type==SQLITE_NULL)continue;
  if(!digest||type!=SQLITE_TEXT)return 0;
  const char *text=(const char*)sqlite3_column_text(q,column);
  if(!text||strlen(text)!=(size_t)sqlite3_column_bytes(q,column))return 0;
  values[i]=text;
 }
 const char *writer=values[0],*schema=values[1],*hash=values[2];
 if((writer&&!client_data_digest(writer))||(schema&&(!client_data_schema_id(schema)||!hash))||
    (hash&&(!writer||!client_data_digest(hash)||!eq(hash,digest))))return 0;
 for(size_t i=0;i<sizeof fields/sizeof *fields;i++)if(values[i])compat_text(row,fields[i],values[i]);
 return 1;
}

static J *compat_storage_describe(sqlite3_stmt *q){
 J *rows=json_object_new_array();
 int rc=SQLITE_ERROR;
 while(rows&&q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  if(sqlite3_column_type(q,0)!=SQLITE_TEXT||sqlite3_column_type(q,1)!=SQLITE_TEXT)break;
  const char *source=(const char*)sqlite3_column_text(q,0),*package=(const char*)sqlite3_column_text(q,1);
  int value_type=sqlite3_column_type(q,2);
  if(!id(source)||strlen(source)!=(size_t)sqlite3_column_bytes(q,0)||
     !id(package)||strlen(package)!=(size_t)sqlite3_column_bytes(q,1)||
     (value_type!=SQLITE_TEXT&&value_type!=SQLITE_NULL))break;
  J *row=json_object_new_object();
  if(!row)break;
  compat_text(row,"source",source);
  compat_text(row,"package",package);
  char digest[65];
  if(value_type==SQLITE_NULL){
   json_object_object_add(row,"sha256",NULL);
  }else{
   const unsigned char *value=sqlite3_column_text(q,2);
   if(!value){json_object_put(row);break;}
   dc_sha256(value,(size_t)sqlite3_column_bytes(q,2),digest);
   compat_text(row,"sha256",digest);
  }
  if(!compat_storage_provenance(q,row,value_type==SQLITE_NULL?NULL:digest)){json_object_put(row);break;}
  if(json_object_array_add(rows,row)){json_object_put(row);break;}
 }
 sqlite3_finalize(q);
 if(rc==SQLITE_DONE)return rows;
 json_object_put(rows);
 return NULL;
}

static J *compat_storage_current(dc_store *s,J *keys){
 sqlite3_stmt *q=prep(s,"WITH keys AS (" COMPAT_STORAGE_KEYS ")"
   " SELECT k.source,k.package,v.value,v.writer_digest,v.data_schema,v.data_sha256 FROM keys k"
   " LEFT JOIN extension_client_storage v USING(source,package) ORDER BY k.source,k.package");
 if(q)bind(q,1,json_object_to_json_string_ext(keys,JSON_C_TO_STRING_PLAIN));
 return compat_storage_describe(q);
}

static int compat_storage_snapshot_matches(dc_store *s,sqlite3_int64 id,J *expected){
 sqlite3_stmt *q=prep(s,"SELECT source,package,value,writer_digest,data_schema,data_sha256 FROM compatibility_storage_snapshots"
   " WHERE transition=? ORDER BY source,package");
 if(q)sqlite3_bind_int64(q,1,id);
 J *saved=compat_storage_describe(q);
 int matches=saved&&json_object_equal(saved,expected);
 json_object_put(saved);
 return matches;
}

static int compat_storage_checkpoint(dc_store *s,sqlite3_int64 id,J *expected){
 sqlite3_stmt *q=prep(s,"WITH keys AS (" COMPAT_STORAGE_KEYS ")"
   " INSERT INTO compatibility_storage_snapshots(transition,source,package,value,writer_digest,data_schema,data_sha256)"
   " SELECT ?2,k.source,k.package,v.value,v.writer_digest,v.data_schema,v.data_sha256 FROM keys k"
   " LEFT JOIN extension_client_storage v USING(source,package)");
 if(q){
  bind(q,1,json_object_to_json_string_ext(expected,JSON_C_TO_STRING_PLAIN));
  sqlite3_bind_int64(q,2,id);
 }
 return step(q)&&compat_storage_snapshot_matches(s,id,expected);
}
#undef COMPAT_STORAGE_KEYS

static int compat_storage_apply(dc_store *s,J *plan){
 J *expected=get(plan,"clientStorage");
 J *actual=compat_storage_current(s,expected);
 int matches=actual&&json_object_equal(actual,expected);
 json_object_put(actual);
 if(!matches)return 0;
 J *restore=get(plan,"restoreClientStorage");
 if(!restore)return 1;
 sqlite3_int64 id=json_object_get_int64(get(plan,"rollback"));
 if(!compat_storage_snapshot_matches(s,id,restore))return 0;
 sqlite3_stmt *q=prep(s,"DELETE FROM extension_client_storage WHERE (source,package) IN"
   " (SELECT source,package FROM compatibility_storage_snapshots WHERE transition=? AND value IS NULL)");
 if(q)sqlite3_bind_int64(q,1,id);
 if(!step(q))return 0;
 q=prep(s,"INSERT INTO extension_client_storage(source,package,value,writer_digest,data_schema,data_sha256)"
   " SELECT source,package,value,writer_digest,data_schema,data_sha256 FROM compatibility_storage_snapshots WHERE transition=? AND value IS NOT NULL"
   " ON CONFLICT(source,package) DO UPDATE SET value=excluded.value,writer_digest=excluded.writer_digest,"
   " data_schema=excluded.data_schema,data_sha256=excluded.data_sha256");
 if(q)sqlite3_bind_int64(q,1,id);
 if(!step(q))return 0;
 actual=compat_storage_current(s,restore);
 matches=actual&&json_object_equal(actual,restore);
 json_object_put(actual);
 return matches;
}

static int compat_storage_collect(dc_store *s,sqlite3_int64 id){
 sqlite3_stmt *q=prep(s,"DELETE FROM compatibility_storage_snapshots WHERE transition IN"
   " (SELECT id FROM compatibility_engine_transitions WHERE state='published' AND id<>?)");
 if(q)sqlite3_bind_int64(q,1,id);
 return step(q);
}
