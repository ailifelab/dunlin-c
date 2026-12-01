#include "dunlin/model_credentials.h"
#include <stdlib.h>
#include <string.h>
char *dc_model_credential_resolve(const char *auth,const char *reference,const dc_model_vault *vault,const dc_credential_resolver_v1 *resolvers,size_t count,int *error){
 if(error)*error=DC_CREDENTIAL_OK;
 if(auth&&!strcmp(auth,"none"))return strdup("");
 if(!reference||!*reference||strlen(reference)>256||count>64||(count&&!resolvers)){if(error)*error=DC_CREDENTIAL_INVALID;return NULL;}
 char *value=NULL;int handled=0;
 for(size_t i=0;i<count;i++){
  if(!resolvers[i].resolve){if(error)*error=DC_CREDENTIAL_INVALID;return NULL;}
  int code=DC_CREDENTIAL_OK;int result=resolvers[i].resolve(resolvers[i].user,auth?auth:"auto",reference,&value,&code);
  if(!result){free(value);value=NULL;continue;}
  handled=1;if(result!=1||!value){free(value);if(error)*error=code?code:DC_CREDENTIAL_SIGN_IN;return NULL;}break;
 }
 if(!handled){
  if(auth&&strcmp(auth,"auto")&&strcmp(auth,"bearer")){if(error)*error=DC_CREDENTIAL_SIGN_IN;return NULL;}
  if(!vault||!vault->load){if(error)*error=DC_CREDENTIAL_VAULT;return NULL;}
  if(!vault->load(vault->user,reference,&value)){free(value);if(error)*error=DC_CREDENTIAL_VAULT;return NULL;}
 }
 if(auth&&!strcmp(auth,"bearer")&&(!value||!*value)){
  free(value);if(error)*error=DC_CREDENTIAL_MISSING;return NULL;
 }
 if(!value)value=strdup("");
 if(!value||strlen(value)>16384||strpbrk(value,"\r\n")){free(value);if(error)*error=DC_CREDENTIAL_INVALID;return NULL;}
 return value;
}
