    loadSecret()
    let id=draft.keychainID
    items[id]="fixture-only"
    let prior=items
    await read(true)
    precondition(reads.isEmpty)
    await read(false)
    precondition(secret==prior[id] && originalSecret==secret)
    entitled=false
    await read(false)
    guard case .unavailable(errSecMissingEntitlement)?=credentialIssue else {fatalError()}
    precondition(secret.isEmpty && originalSecret==nil && reads.count==1)
    entitled=true
    await read(true)
    precondition(reads.count==1 && interactive.isEmpty)
    print("PASS missing entitlement clears prior value without vault access, unprompted retry blocked")
    await read(false)
    precondition(secret==prior[id])
    readStatus=errSecDecode
    await read(false)
    guard case .invalid?=credentialIssue else {fatalError()}
    precondition(secret.isEmpty && originalSecret==nil)
    readStatus=errSecSuccess
    await read(false)
    precondition(secret==prior[id])
    // 模拟外部移除，编辑器只能清空副本，不能重新创建项目。
    items.removeValue(forKey:id)
    await read(false)
    precondition(secret.isEmpty && originalSecret==nil && credentialIssue==nil && items.isEmpty)
    items=prior
    await read(false)
    precondition(secret==prior[id])
    print("PASS decode failure and missing item clear prior copy, no recreation, reread recovered")
    locked.insert(id)
    await read(false)
    precondition(credentialIssue?.requiresAuthorization==true && secret.isEmpty && originalSecret==nil)
    readStatus=errSecUserCanceled
    await read(false)
    guard case .cancelled?=credentialIssue else {fatalError()}
    let cancelledCount=reads.count
    await read(true)
    precondition(reads.count==cancelledCount)
    precondition(interactive.isEmpty && items==prior && writes.isEmpty)
    readStatus=errSecSuccess
    locked.remove(id)
    await read(false)
    precondition(secret==prior[id] && originalSecret==secret && credentialIssue==nil && interactive.isEmpty)
    print("PASS locked item cancellation blocks interactive retry, silent recovery, zero writes")
    let count=reads.count
    for key in ["","a\0b",String(repeating:"é",count:129)] {
      guard case .failure(.invalid)=readCredential(key,allowInteraction:true) else {fatalError()}
    }
    precondition(reads.count==count && writes.isEmpty && items==prior)
    print("PASS empty, NUL and 258-byte references blocked before vault access")
