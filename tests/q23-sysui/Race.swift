  // 在生产回调返回后计数，防止迟到测试因尚未回调而误过。
  var completed=0
  func readEditorCredential(_ id:String, allowInteraction:Bool,
    completion:@escaping @MainActor (Result<String?,ModelCredentialError>)->Void) {
    I04.readEditorCredential(id,allowInteraction:allowInteraction) { [self] result in
      completion(result)
      completed+=1
    }
  }
  func test() async {
    // 私有配置初始化
    let id=draft.keychainID
    items[id]="café"
    let prior=items
    loadSecret()
    await read(false)
    precondition(secret==prior[id] && originalSecret==secret)
    secretTarget=1
    readStatus=errSecAuthFailed
    await read(false)
    precondition(secret.isEmpty && originalSecret==nil && secretTarget==nil && loaded && !secretChanged)
    precondition(credentialIssue?.requiresAuthorization==true && interactive.isEmpty)
    readStatus=errSecSuccess
    await read(false)
    precondition(credentialIssue==nil && secret==prior[id] && originalSecret==secret && interactive.isEmpty)
    print("PASS silent auth failure cleared both copies and target, silent retry restored persisted fixture")
    readStatus=errSecNotAvailable
    await read(false)
    precondition(secret.isEmpty && originalSecret==nil && credentialIssue != nil && interactive.isEmpty)
    readStatus=errSecSuccess
    await read(false)
    precondition(secret==prior[id] && originalSecret==secret && credentialIssue==nil)
    print("PASS silent unavailable cleared copies and silent reread succeeded")
    for mode in ["epoch","revision","draft","edit","unicode","target","attempt","success-edit"] {
      let old=completed
      let next=UUID()
      readStatus=mode=="success-edit" ? errSecSuccess : errSecAuthFailed
      readExistingSecret(allowInteraction:false)
      let pending=credentialRead
      readExistingSecret(allowInteraction:false)
      precondition(pending != nil && credentialRead==pending)
      switch mode {
      case "epoch": store.identityEpoch+=1
      case "revision": store.configRevision+=1
      case "draft": draft.name="changed"
      case "edit","success-edit": secret="private-edit"
      case "unicode": secret="cafe\u{301}"
      case "target": secretTarget=1
      case "attempt": credentialRead=next
      default: fatalError()
      }
      let expected=Array(secret.utf8),target=secretTarget
      for _ in 0..<200 where completed==old {try! await Task.sleep(nanoseconds:5_000_000)}
      precondition(completed==old+1 && reads.count==completed && credentialRead==(mode=="attempt" ? next : nil))
      precondition(Array(secret.utf8)==expected && originalSecret==prior[id] && credentialIssue==nil && secretTarget==target)
      if mode=="edit" {
        secretTarget=1
        precondition(secretChanged)
        readExistingSecret(allowInteraction:false)
        precondition(credentialRead==nil)
      }
      print("PASS stale callback ignored and duplicate suppressed",mode)
      store.identityEpoch=1
      store.configRevision=4
      draft=original
      credentialRead=nil
      secretTarget=nil
      secret=prior[id]!
    }
    precondition(items==prior && writes.isEmpty && interactive.isEmpty && reads.allSatisfy{$0==id})
    precondition(call(db,list)==before)
    dc_close(db)
    let reopened=dc_open(dir)!
    precondition(call(reopened,list)==before)
    dc_close(reopened)
    print("PASS unchanged memory vault, zero writes, private config.list identical after reopen",completed,"callbacks")
