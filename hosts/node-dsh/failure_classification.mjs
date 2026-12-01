const unavailableCodes=new Set([
 'EAI_AGAIN','ENOTFOUND','ECONNREFUSED','ECONNRESET','ECONNABORTED','EHOSTUNREACH',
 'ENETUNREACH','ENETDOWN','EPIPE','UND_ERR_SOCKET'
]);
const timeoutCodes=new Set([
 'ETIMEDOUT','ESOCKETTIMEDOUT','UND_ERR_CONNECT_TIMEOUT','UND_ERR_HEADERS_TIMEOUT','UND_ERR_BODY_TIMEOUT'
]);

// Classify on typed transport facts. Message text and plugin-provided
// failureCategory properties have no role in this decision.
export function ordinaryFailureCategory(error){
 if(error instanceof Response)return error.status===429?'rate_limited':undefined;
 if(!(error instanceof Error))return undefined;
 if(error instanceof DOMException){
  if(error.name==='AbortError')return 'cancelled';
  if(error.name==='TimeoutError')return 'network_timeout';
 }
 if(error.status===429||error.statusCode===429)return 'rate_limited';
 if(error.name==='AbortError'&&error.code==='ABORT_ERR'){
  return error.cause instanceof DOMException&&error.cause.name==='TimeoutError'?'network_timeout':'cancelled';
 }
 const code=error.code??(error instanceof TypeError&&error.cause instanceof Error?error.cause.code:undefined);
 if(timeoutCodes.has(code))return 'network_timeout';
 if(unavailableCodes.has(code))return 'network_unavailable';
 return undefined;
}
