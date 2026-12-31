import Foundation
struct WorkspaceReply<T: Decodable>:Decodable { let ok:Bool;let error:String?;let data:T? }
struct ConfigRegistry:Decodable {let revision:Int64}
struct Profile {
 let id:String
 var maxOutput=512,hasKnownContextWindow=true
 var knownInputLimit:Int?=nil
 var contextRange:RangeInfo?=nil
}
struct RangeInfo {let output:Int}
struct Preferences {
 let automatic=false,memory=false,rag=false,projectPTCOnly=false
 func request(for profile:Profile,budget:RangeInfo?)->[String:Any]{fatalError()}
}
struct Project {let id,path,policy:String}
struct ChatCommit:Decodable {let chat:String;let settlesModel:Bool}
final class Callbacks:@unchecked Sendable {
 let grantCancellation=NativeGrantCancellation()
 let lock=NSLock()
 var stopped=false
 var approve:(String,String)->Int32={_,_ in 0}
 var event:(String,String)->Void={_,_ in}
 func cancel(){lock.lock();stopped=true;lock.unlock()}
 func isCancelled()->Bool{lock.lock();defer{lock.unlock()};return stopped}
}
// 所有人工审批均拒绝，不加载系统凭据。仅给本地合成辅助请求注入固定测试值。
final class AgentApprovalRequest {
 let worker:Callbacks
 init?(worker:Callbacks,job:AgentJob,tool:String,arguments:String,origin:AgentJobOrigin?){
   self.worker=worker; print("拒绝动作",tool)
 }
 func finish(_ value:Int32){precondition(value==0)}
 func wait()->Int32{0}
}
struct ActiveApproval {let request:AgentApprovalRequest;func cancel(){}}
func modelCredential(_ profile:Profile,directory:URL,allowInteraction:Bool)->Result<String,Error>{
 precondition(!allowInteraction)
 return .success(profile.id=="fixture" ? "private-synthetic":"")
}
func withAgentModelVault<T>(_ body:(inout dc_model_vault)->T)->T{var v=dc_model_vault();return body(&v)}
func withLocalEmbeddingVault<T>(directory:URL,_ body:(inout dc_model_vault)->T)->T{var v=dc_model_vault();return body(&v)}
func rejectDeepSeekCredential(_ profile:Profile,directory:URL,secret:String){fatalError()}
func agentActivityLabel(for name:String,payload:String)->String?{nil}
func workflowStopNotice(requested:Bool,status:String,detail:String)->String?{nil}
final class WorkspaceStore:@unchecked Sendable {
 let queue=DispatchQueue(label:"owned.team"),agentMailQueue=DispatchQueue(label:"owned.mail")
 let objectWillChange=ObservableObjectPublisher()
 let directory:URL
 var handle:NativeStoreReference?
 var pendingIdentitySwitch:String?,mediaCallID:String?,activeAgentID:String?
 var currentIdentity:Profile?=Profile(id:"local")
 var identityEpoch:Int64=1,nativeAgentEpoch:Int64=1,configRevision:Int64=1
 var workspaceTransitioning=false,creatingChat=false,attachmentInteraction=false,terminating=false,stopping=false
 var busy=false,hasChatRuns=false,configurationReady=true,switchingModel=false,configSaving=false,checkingConnection=false
 var agentWorkers=[String:Callbacks](),helperWorkers=[String:Callbacks]()
 var helperReading=false,agentQueueRunning=false,agentHasOlderJobs=false,agentLoading=false,nativeAgentReading=false
 var agentRequestID=UUID(),agentQueueReadToken=UUID(),agentError="",agentQueueProject=""
 var chats=[Chat]()
 var agentJobs=[AgentJob](),nativeAgentFailures=Set<String>(),agentRunningIDs=Set<String>(),agentLiveTruncated=Set<String>()
 var agentLiveText=[String:String](),agentSourceRevision=[String:Int](),agentWorkerProjects=[String:String](),agentWorkflowActivity=[String:String]()
 var manualAgentPermissions:ManualAgentPermissions?
 var agentProgressReadAt=Date.distantPast
 var agentApprovalRequests=[AgentApprovalRequest](),agentActiveApproval:ActiveApproval?
 let profiles=[Profile(id:"m"),Profile(id:"fixture")]
 let projects:[Project]
 let generalPreferences=Preferences(),contextPreferences=Preferences(),knowledgePreferences=Preferences()
 init(_ path:String,_ raw:OpaquePointer){
   directory=URL(fileURLWithPath:path)
   handle=NativeStoreReference(raw:raw)
   projects=["project","other"].map{Project(id:$0,path:URL(fileURLWithPath:path).deletingLastPathComponent().appendingPathComponent("private-folder-"+$0).path,policy:"ask")}
 }
 func acceptConfiguration(_ registry:ConfigRegistry){configRevision=registry.revision}
 func stop(){fatalError()}
 func presentAgentApproval(){}
 func publishWorkflowStop(_ s:String,chat:String){}
 func reload(){}
 func reloadGrants(){}
 func reloadReceipts(){}
 func prepareIndex(){}
 func loadMessages(){}
}
// 主连接由 Python 临时身份夹具借给宿主，只有生产入口创建的工作连接需要本层关闭。
final class NativeStoreReference:@unchecked Sendable {
 let raw:OpaquePointer
 let borrowed:Bool
 init(raw:OpaquePointer){self.raw=raw;borrowed=raw==borrowedOwner}
 deinit{if !borrowed{dc_close(raw)}}
}
private var borrowedOwner:OpaquePointer?
