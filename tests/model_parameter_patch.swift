import Foundation
@main struct ParameterPatchChecks {
 static func main() throws {
  var model=ModelProfile();model.id="owned";model.name="owned parameters";model.providerID="provider";model.credentialID="reference";model.credentialRevision=7
  model.contextLimit=8192;model.outputLimit=2048;model.maxOutput=1024;model.contextBudget=6144;model.reasoningCapabilities=["levels"];model.inputModalities=["text","image"];model.chatVisible=false
  model.temperature=0.35;model.systemPrompt="keep owned instructions"
  let patch=ModelParameterPatch(maxOutput:1536,contextBudget:7000,reasoningEffort:"high")
  let changed=try patch.applying(to:model);var expected=model;expected.maxOutput=1536;expected.contextBudget=7000;expected.reasoningEffort="high"
  precondition(changed==expected && model.maxOutput==1024)
  for invalid in [ModelParameterPatch(maxOutput:2049),ModelParameterPatch(contextBudget:8193),ModelParameterPatch(contextBudget:1500),ModelParameterPatch(reasoningEffort:"xhigh")] {
   do { _=try invalid.applying(to:model);preconditionFailure("Invalid patch accepted") } catch {}
  }
  var declared = changed
  declared.declareEfforts(["low"], enabled: false)
  precondition(declared.availableEfforts == ["default","medium","high"] && declared.reasoningEffort == "high")
  declared.declareEfforts(["high"], enabled: false)
  precondition(declared.availableEfforts == ["default","medium"] && declared.selectedThinkingControl == "default")
  declared.protocolName = "anthropic"
  declared.declareEfforts(["xhigh","minimal","ultra","high"], enabled: true)
  precondition(declared.reasoningCapabilities == ["medium","high"])
  var exact=model;exact.reasoningCapabilities=["low","high","max"]
  precondition(exact.availableEfforts==["default","low","high","max"])
  let maximum=try ModelParameterPatch(reasoningEffort:"max").applying(to:exact);precondition(maximum.reasoningEffort=="max")
  do {_=try ModelParameterPatch(reasoningEffort:"medium").applying(to:exact);preconditionFailure("Undeclared medium accepted")}catch{}
  exact.reasoningCapabilities=["minimal","xhigh","ultra"];exact.protocolName="responses"
  precondition(exact.availableEfforts==["default","minimal","xhigh","ultra"])
  exact.protocolName="anthropic";precondition(exact.availableEfforts==["default"])
  var toggle=model;toggle.reasoningCapabilities=nil;toggle.thinkingToggleSupported=true
  precondition(toggle.availableEfforts==["default","thinking-on","thinking-off"])
  let on=try ModelParameterPatch(reasoningEffort:"thinking-on").applying(to:toggle);precondition(on.enableThinking==true && on.reasoningEffort==nil && on.selectedThinkingControl=="thinking-on")
  let off=try ModelParameterPatch(reasoningEffort:"thinking-off").applying(to:on);precondition(off.enableThinking==false && off.reasoningEffort==nil && off.selectedThinkingControl=="thinking-off")
  let reset=try ModelParameterPatch(reasoningEffort:"default").applying(to:off);precondition(reset.enableThinking==nil && reset.reasoningEffort==nil)
  toggle.protocolName="responses";precondition(toggle.availableEfforts==["default"])
  do {_=try ModelParameterPatch(reasoningEffort:"thinking-off").applying(to:toggle);preconditionFailure("Non-Chat toggle accepted")}catch{}
  var unknown=model;unknown.contextLimit=nil
  do {_=try ModelParameterPatch(contextBudget:4096).applying(to:unknown);preconditionFailure("Unknown budget accepted")}catch{}
  var unsupported=model;unsupported.reasoningCapabilities=nil
  precondition(unsupported.availableEfforts==["default"])
  do {_=try ModelParameterPatch(reasoningEffort:"low").applying(to:unsupported);preconditionFailure("Unsupported effort accepted")}catch{}
  var originals=[model,unsupported];let before=originals
  do {let all=try originals.map {try ModelParameterPatch(reasoningEffort:"high").applying(to:$0)};originals=all;preconditionFailure("Invalid batch accepted")}catch{}
  precondition(originals==before)
  print("PASS production Swift parameter patch preserves connection/credential/visibility/other fields; exact budget and output limits; default-only effort; unsupported mixed batch leaves all inputs unchanged")
 }
}
