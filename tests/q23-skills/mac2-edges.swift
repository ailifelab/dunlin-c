 case "fileEdges":
   for name in ["link","over","pipe"] {
     let url=share.deletingLastPathComponent().appendingPathComponent(name)
     verify((try? SharedSkillPackage.read(url)) == nil,"H12 refused "+name)
   }
   pane.previewShared(at:share);drain()
   verify(pane.sharedPackage?.digest==a[3],"H12 accepted 65536 bytes")
