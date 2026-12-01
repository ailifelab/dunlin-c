/* Only enforce facts that can be recovered deterministically from the selected
 * exchange. Free-form prose outside these checksum conventions is reviewed by
 * the user, as before. */
#include <ctype.h>
#include <strings.h>

enum { proposal_sha_unknown=1u<<5 };
static const char *const proposal_sha_names[]={"SHA-1","SHA-224","SHA-256","SHA-384","SHA-512"};

typedef struct {
 const char *algorithm;
 unsigned algorithm_flag;
 int equal_digest_required;
 int dry_run_without_destination;
} proposal_evidence;

static int proposal_contains_any(const char *value,const char *const *phrases){
 if(!value)return 0;
 for(;*value;value++){
  for(size_t i=0;phrases[i];i++)
   if(!strncasecmp(value,phrases[i],strlen(phrases[i])))return 1;
 }
 return 0;
}

static unsigned proposal_sha_algorithms(const char *value){
 unsigned found=0;
 if(!value)return 0;
 for(const char *p=value;*p;p++){
  if(p!=value&&isalnum((unsigned char)p[-1]))continue;
  if(strncasecmp(p,"sha",3))continue;
  const char *number=p+3;
  if(*number=='-'||*number==' ')number++;
  if(!isdigit((unsigned char)*number))continue;
  const char *end=number;
  while(isdigit((unsigned char)*end))end++;
  unsigned id=proposal_sha_unknown;
  for(size_t i=0;i<sizeof proposal_sha_names/sizeof *proposal_sha_names;i++){
   const char *name=proposal_sha_names[i]+4;
   if(!isalnum((unsigned char)*end)&&(size_t)(end-number)==strlen(name)&&!memcmp(name,number,strlen(name)))
    id=1u<<i;
  }
  found|=id;
  p=end-1;
 }
 return found;
}

static const char *const proposal_source_words[]={"source","original file","源文件","原文件",NULL};
static const char *const proposal_destination_words[]={"destination","target file","copied file","目标文件","副本","目的文件",NULL};
static const char *const proposal_digest_words[]={"digest","hash","checksum","摘要","哈希","校验和",NULL};
static const char *const proposal_compare_words[]={"compare","match","equal","identical","比较","一致","相同","匹配",NULL};
static const char *const proposal_equal_words[]={"match","equal","identical","same digest","same hash","一致","相同","相等","匹配",NULL};
static const char *const proposal_dry_run_words[]={"dry run","dry-run","trial","original run","试跑","试运行","演练","原运行",NULL};
static const char *const proposal_unavailable_words[]={"no access","could not","cannot read","can't read","unavailable","not accessible","not read","not available","尚无法","无法读取","未能读取","不能读取","不可读",NULL};
static const char *const proposal_completed_words[]={"copy was verified","copy has been verified","digests matched","hashes matched","副本已通过验证","副本已验证","摘要已匹配",NULL};

static int proposal_digest_comparison(const char *value,const char *const *comparison){
 return proposal_contains_any(value,proposal_digest_words)&&proposal_contains_any(value,comparison);
}

static const char *const proposal_mismatch_words[]={
 "do not match","does not match","don't match","doesn't match","not equal","not identical",
 "mismatch","different digests","digests differ","hashes differ","不一致","不匹配","不相同","不相等",NULL
};
static const char *const proposal_mismatch_allowed[]={
 "accept even if","pass even if","mismatch is allowed","mismatch is acceptable","allow a mismatch",
 "do not have to match","not required to match","need not match","regardless of whether",
 "也可以通过","也可通过","也能通过","允许不一致","无须一致","无需一致",NULL
};
static const char *const proposal_mismatch_rejected[]={
 "reject","fail the","fails the","do not accept","must not pass","不通过","拒绝","判为失败",NULL
};

/* A mismatch described as a failure is an equivalent equality check. A
 * neutral mention of mismatch is not, and explicit permission is a conflict. */
static int proposal_equality_check(const char *value){
 if(!proposal_contains_any(value,proposal_digest_words))return 0;
 if(proposal_contains_any(value,proposal_mismatch_allowed))return -1;
 if(proposal_contains_any(value,proposal_mismatch_words))
  return proposal_contains_any(value,proposal_mismatch_rejected);
 return proposal_contains_any(value,proposal_equal_words);
}

static int proposal_pending_destination(const char *value){
 return proposal_contains_any(value,proposal_destination_words)&&
        proposal_contains_any(value,proposal_dry_run_words)&&proposal_contains_any(value,proposal_unavailable_words);
}

static proposal_evidence proposal_selected_evidence(J *pair){
 proposal_evidence evidence={0};
 const char *user=str(pair,"user"),*assistant=str(pair,"assistant");
 unsigned flags=proposal_sha_algorithms(user)|proposal_sha_algorithms(assistant);
 for(size_t i=0;i<sizeof proposal_sha_names/sizeof *proposal_sha_names;i++){
  if(flags==(1u<<i)){
   evidence.algorithm=proposal_sha_names[i];
   evidence.algorithm_flag=flags;
   break;
  }
 }
 if(!evidence.algorithm)return evidence;
 const char *selected[]={user,assistant};
 for(size_t i=0;i<sizeof selected/sizeof *selected;i++){
  const char *value=selected[i];
  if(proposal_digest_comparison(value,proposal_compare_words)&&proposal_contains_any(value,proposal_source_words)&&
     proposal_contains_any(value,proposal_destination_words))evidence.equal_digest_required=1;
  if(proposal_pending_destination(value))evidence.dry_run_without_destination=1;
 }
 return evidence;
}

static int proposal_attach_evidence(J *pair,proposal_evidence evidence){
 if(!evidence.algorithm)return 1;
 J *facts=json_object_new_object();
 if(!facts)return 0;
 text(facts,"checksumAlgorithm",evidence.algorithm);
 if(evidence.equal_digest_required)text(facts,"checkCondition","Compute the source and destination digests separately. The check passes only if they match.");
 if(evidence.dry_run_without_destination)text(facts,"sourceLimitation","During the original dry run the destination could not be read; verification remains pending.");
 if(!json_object_object_add(pair,"sourceEvidence",facts))return 1;
 json_object_put(facts);
 return 0;
}

static int proposal_preserves_evidence(J *fields,proposal_evidence evidence){
 if(!evidence.algorithm)return 1;
 unsigned algorithms=0;
 int equal=0,source=0,destination=0;
 int pending=proposal_pending_destination(str(fields,"applicability"));
 const char *names[]={"steps","checks"};
 for(size_t i=0;i<sizeof names/sizeof *names;i++){
  J *items=get(fields,names[i]);
  for(size_t j=0;j<json_object_array_length(items);j++){
   const char *line=json_object_get_string(json_object_array_get_idx(items,j));
   algorithms|=proposal_sha_algorithms(line);
   if(i==0){
    source|=proposal_contains_any(line,proposal_source_words);
    destination|=proposal_contains_any(line,proposal_destination_words);
   }else{
    int comparison=proposal_equality_check(line);
    if(evidence.equal_digest_required&&comparison<0)return 0;
    equal|=comparison>0;
    pending|=proposal_pending_destination(line);
   }
   if(evidence.dry_run_without_destination&&proposal_contains_any(line,proposal_completed_words))return 0;
  }
 }
 if(evidence.dry_run_without_destination&&proposal_contains_any(str(fields,"applicability"),proposal_completed_words))return 0;
 return algorithms==evidence.algorithm_flag&&(!evidence.equal_digest_required||(source&&destination&&equal))&&
        (!evidence.dry_run_without_destination||pending);
}
