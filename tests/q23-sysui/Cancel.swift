    loadSecret()
    let id=draft.keychainID
    items[id]="synthetic-only"
    let before=items
    readStatus=errSecSuccess
    readExistingSecret(allowInteraction:false)
    store.configRevision+=1
    for _ in 0..<200 where credentialRead != nil { try! await Task.sleep(nanoseconds:5_000_000) }
    precondition(credentialRead==nil && secret.isEmpty && originalSecret==nil && reads.count==1)
    print("PASS late successful read ignored after configuration change")
    await read(false)
    precondition(secret==items[id] && originalSecret==items[id] && !secretChanged)
    readStatus=errSecAuthFailed
    await read(false)
    precondition(credentialIssue?.requiresAuthorization==true)
    readStatus=errSecUserCanceled
    await read(false)
    guard case .cancelled?=credentialIssue else { fatalError() }
    precondition(items==before && writes.isEmpty && interactive.isEmpty)
    let retained = !secret.isEmpty || originalSecret != nil
    print(retained ? "FAIL" : "PASS","post-success cancellation: secretPresent",!secret.isEmpty,"originalPresent",originalSecret != nil,"writes",writes.count)
    if retained {exit(1)}
