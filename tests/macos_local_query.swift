import CDesktop
import Foundation

@main struct MacLocalQueryFixture {
  static func main() throws {
    let args = CommandLine.arguments
    let directory = URL(fileURLWithPath:args[1],isDirectory:true)
    let port = Int(args[2])!
    let alternate = Int(args[3])!
    let queue = DispatchQueue(label:"dunlin.query.fixture")
    guard let raw=dc_open(directory.path), dc_bind_identity(raw,"fixture") == 1 else {
      fatalError("isolated store unavailable")
    }
    let store = NativeStoreReference(raw:raw)
    func wire(_ request:[String:Any]) -> String {
      String(decoding:try! JSONSerialization.data(withJSONObject:request),as:UTF8.self)
    }
    func decode(_ response:UnsafeMutablePointer<CChar>?) -> [String:Any] {
      guard let response else {fatalError("no response")}
      defer {dc_free(response)}
      let envelope=try! JSONSerialization.jsonObject(with:Data(String(cString:response).utf8)) as! [String:Any]
      precondition(envelope["ok"] as? Bool == true, "\(envelope)")
      return envelope["data"] as! [String:Any]
    }
    func vector(_ request:[String:Any]) -> [String:Any] {
      queue.sync {decode(dc_knowledge_vector_call(store.raw,wire(request)))}
    }
    func configure(_ target:Int, protected:Bool) -> [String:Any] {
      vector(["op":"local.configure","enabled":true,"port":target,"wireModel":"fixture/embedding@1",
              "ipv6":false,"version":"r1","dimensions":2,"requiresBearer":protected])
    }
    func add(_ id:String,_ content:String,_ coefficients:[Double]) {
      _ = queue.sync {decode(dc_knowledge_call(store.raw,wire(["op":"knowledge.add","id":id,
        "name":id,"scope":"global","scopeID":"","text":content])))}
      let pending=vector(["op":"next"])
      precondition(pending["node"] as? String == id+":chunk:0")
      _ = vector(["op":"commit","job":pending["job"]!,"ticket":pending["ticket"]!,"vector":coefficients])
    }
    func names(_ data:[String:Any]) -> [String] {
      (data["rows"] as! [[String:Any]]).map {$0["id"] as! String}
    }

    let page = wire(["op":"knowledge.search.page","kind":"chunk","scope":"global","scopeID":"",
                     "query":"beacon","related":true])
    let model = configure(port,protected:true)["model"] as! String
    add("term","Beacon signal in winter",[0,1])
    add("meaning","A harbour lamp tracks vessels",[0.5,-1.25])
    let key = LocalIndexSettings.credentialID(model:model,directory:directory)
    let protected = LocalIndexWorker(store:store,queue:queue,directory:directory){name in
      precondition(name==key)
      return .success("synthetic-fixture-secret")
    }
    let fused = decode(protected.query(page))
    precondition(names(fused)==["meaning:chunk:0","term:chunk:0"] && fused["semantic"] as? String == "used")
    let missing = LocalIndexWorker(store:store,queue:queue,directory:directory){_ in .success(nil)}
    let fallen = decode(missing.query(page))
    precondition(names(fallen)==["term:chunk:0"] && fallen["semantic"] == nil)

    let changed = LocalIndexWorker(store:store,queue:queue,directory:directory){_ in
      _ = configure(alternate,protected:true)
      return .success("synthetic-fixture-secret")
    }
    precondition(names(decode(changed.query(page))) == ["term:chunk:0"])
    _ = configure(port,protected:false)
    let anonymous = LocalIndexWorker(store:store,queue:queue,directory:directory){_ in
      fatalError("anonymous query consulted the vault")
    }
    let delayed=wire(["op":"knowledge.search.page","kind":"chunk","scope":"global","scopeID":"",
                      "query":"delayed beacon","related":true])
    let completion=DispatchSemaphore(value:0)
    DispatchQueue.global().async {
      precondition(anonymous.query(delayed)==nil)
      completion.signal()
    }
    let signal=directory.appendingPathComponent("held").path
    let deadline=DispatchTime.now()+DispatchTimeInterval.seconds(5)
    while !FileManager.default.fileExists(atPath:signal) {
      precondition(DispatchTime.now()<deadline,"fixture request did not arrive")
      Thread.sleep(forTimeInterval:0.01)
    }
    let storeDeadline=DispatchTime.now()+DispatchTimeInterval.seconds(1)
    _ = vector(["op":"local.settings"])
    precondition(DispatchTime.now()<storeDeadline,"HTTP held the store queue")
    anonymous.cancel()
    precondition(completion.wait(timeout:.now()+DispatchTimeInterval.seconds(3)) == .success)
    let lexical = decode(LocalIndexWorker(store:store,queue:queue,directory:directory).query(page))
    precondition(names(lexical)==["term:chunk:0"] && lexical["semantic"] == nil)
    print("PASS macOS worker fused, checked target-bound credentials, cancelled and preserved lexical fallback")
  }
}
