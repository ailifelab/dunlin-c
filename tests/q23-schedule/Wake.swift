import AppKit
// WAKE
private final class Host {
  struct Handle {let raw:OpaquePointer}
  struct Row {let id:String}
  var handle:Handle?
  let chats=[Row(id:"clock")]
  let selected="clock", identityEpoch:Int64=1
  var scheduleEpoch:Int64?,scheduleCursor:String?
  var scheduleAttempts:[String:ContinuousClock.Instant]=[:]
  var draft="待发送"
  let pendingAttachment:Int?=nil, pendingIdentitySwitch:Int?=nil
  let goalWakes:[Int]=[],queuedAttachments:[Int]=[]
  var scanningSchedule=false
  let busy=false,workspaceTransitioning=false,configurationReady=true,chatCatalogLoaded=true
  let switchingModel=false,checkingConnection=false,configSaving=false
  let queue=DispatchQueue(label:"q23.private")
  let cfg:String
  var calls=0
  init(_ root:String,_ port:Int) {
    handle=Handle(raw:dc_open(root)!)
    cfg=#"{"base_url":"http://127.0.0.1:\#(port)/v1","model":"owned-schedule-model","protocol":"chat","stream":false,"desktop_profile_id":"owner-profile","desktop_auth":"none","desktop_tools":"ask"}"#
  }
  func decode<T:Decodable>(_ raw:UnsafeMutablePointer<CChar>?,as:T.Type)->T? {
    guard let raw else {return nil}
    defer {dc_free(raw)}
    return try! JSONDecoder().decode(T.self,from:Data(bytes:raw,count:strlen(raw)))
  }
  func run(input:String?,scheduled:ScheduledWake) {
    precondition(scheduled.chat==selected && scheduled.model=="owner-profile")
    let response=dc_schedule_tick_with_knowledge(handle!.raw,selected,cfg,scheduled.decision,nil,"",nil)!
    defer {dc_free(response)}
    let result=try! JSONSerialization.jsonObject(with:Data(bytes:response,count:strlen(response))) as! [String:Any]
    print("poll",scheduled.decision,result["status"]!)
    precondition(result["status"] as? String=="completed")
    calls+=1
  }
// POLL
  func check(_ expected:Int) {
    pollScheduledWake()
    precondition(scanningSchedule)
    let deadline=Date().addingTimeInterval(10)
    while scanningSchedule && Date()<deadline {RunLoop.main.run(until:Date().addingTimeInterval(0.02))}
    precondition(!scanningSchedule && calls==expected)
  }
  func test(_ expected:Int) {
    check(0)
    if expected==1 {precondition(scheduleCursor==selected)}
    draft=""
    check(expected)
    check(expected)
    dc_close(handle!.raw)
    print("PASS private AppKit poll draft gate, dispatch count",calls)
  }
}
@main struct Offscreen {
  @MainActor static func main(){
    let app=NSApplication.shared
    app.setActivationPolicy(.prohibited)
    let window=NSWindow(contentRect:NSRect(x:-100000,y:-100000,width:16,height:16),styleMask:.borderless,backing:.buffered,defer:false)
    window.alphaValue=0
    window.ignoresMouseEvents=true
    window.orderBack(nil)
    defer {window.orderOut(nil)}
    precondition(window.isVisible && !window.isKeyWindow && !app.isActive)
    let a=CommandLine.arguments
    Host(a[1],Int(a[2])!).test(Int(a[3])!)
  }
}
