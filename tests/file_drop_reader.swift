import AppKit
import UniformTypeIdentifiers
@main struct FileDropChecks {
 static func provider(_ value:String,delay:Double=0)->NSItemProvider {
  let p=NSItemProvider();p.registerDataRepresentation(forTypeIdentifier:FileDropReader.type,visibility:.all){done in
   DispatchQueue.global().asyncAfter(deadline:.now()+delay){done(Data(value.utf8),nil)};return nil
  };return p
 }
 static func read(_ items:[NSItemProvider],timeout:Double=2) async -> Result<[URL],FileDropReader.Failure> {
  await withCheckedContinuation{next in precondition(FileDropReader.read(items,timeout:timeout){next.resume(returning:$0)})}
 }
 static func main() async throws {
  let urls=[URL(fileURLWithPath:"/owned/first file.txt"),URL(fileURLWithPath:"/owned/second.txt")]
  let result=await read([provider(urls[0].absoluteString,delay:0.03),provider(urls[1].absoluteString)])
  guard case .success(let loaded)=result else{fatalError("Valid file URLs not decoded")};precondition(loaded==urls)
  let native=await read([NSItemProvider(object:urls[0] as NSURL)])
  guard case .success(let nativeURLs)=native,nativeURLs==[urls[0]] else{fatalError("Native NSURL provider was not decoded")}
  let mixed=await read([provider(urls[0].absoluteString),provider("https://example.invalid/not-a-file")]);if case .success=mixed{fatalError("Partial/foreign URL drop accepted")}
  let remote=await read([provider("file://other-host/owned/first.txt")]);if case .success=remote{fatalError("Remote file host accepted")}
  let text=NSItemProvider(item:"plain text" as NSString,typeIdentifier:UTType.plainText.identifier)
  precondition(!FileDropReader.read([text]){_ in fatalError("Unrelated text was consumed")})
  let tooMany=await read(Array(repeating:provider(urls[0].absoluteString),count:65));guard case .failure(.limit)=tooMany else{fatalError("Missing count limit")}
  let slow=await read([provider(urls[0].absoluteString,delay:0.25)],timeout:0.02);if case .success=slow{fatalError("Provider deadline not enforced")}
  try await Task.sleep(nanoseconds:300_000_000)
  print("PASS actual NSItemProvider file-URL decoding keeps order/space/path identity; mixed invalid and foreign-host drops rejected atomically; plain text untouched; count/deadline limits and late completion one-shot")
 }
}
