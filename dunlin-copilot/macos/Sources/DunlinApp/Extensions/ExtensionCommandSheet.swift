import SwiftUI
indirect enum JSONValue:Codable {
  case object([String:JSONValue]),array([JSONValue]),string(String),integer(Int64),number(Double),bool(Bool),null
  init(from decoder:Decoder)throws{
    let c=try decoder.singleValueContainer()
    if c.decodeNil(){self = .null}
    else if let v=try? c.decode(Bool.self){self = .bool(v)}
    else if let v=try? c.decode(Int64.self){self = .integer(v)}
    else if let v=try? c.decode(Double.self){self = .number(v)}
    else if let v=try? c.decode(String.self){self = .string(v)}
    else if let v=try? c.decode([String:JSONValue].self){self = .object(v)}
    else{self = .array(try c.decode([JSONValue].self))}
  }
  func encode(to encoder:Encoder)throws{var c=encoder.singleValueContainer();switch self{case .object(let v):try c.encode(v);case .array(let v):try c.encode(v);case .string(let v):try c.encode(v);case .integer(let v):try c.encode(v);case .number(let v):try c.encode(v);case .bool(let v):try c.encode(v);case .null:try c.encodeNil()}}
  var formatted:String{let encoder=JSONEncoder();encoder.outputFormatting=[.prettyPrinted,.sortedKeys,.withoutEscapingSlashes];return (try? encoder.encode(self)).flatMap{String(data:$0,encoding:.utf8)} ?? ""}
}
struct ExtensionCommandSelection:Identifiable {
  struct Workbench {
    let owner, digest: String
    let epoch: Int64
    let chat: String?
    let configurationHash: String
    let item: PluginWorkbenchMenu.Item
  }
  var id:String{source+":"+package+":"+command}
  let source:String;let package:String;let command:String;let title:String
  var version:String?=nil;var instance:String?=nil
  var workbench:Workbench?=nil
}
struct ExtensionCommandSheet:View {
  @EnvironmentObject var store:WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let selection:ExtensionCommandSelection
  @State private var arguments="{}";@State private var commandInput="";@State private var result="";@State private var error="";@State private var busy=false
  @State private var cancel:Callbacks?
  @State private var attachChat=false
  var body:some View {
    VStack(alignment:.leading,spacing:18){
      HStack{Text(selection.title).font(.title2.weight(.semibold));Spacer();SheetDismissButton(appText("common.done"), dismiss: dismiss).disabled(busy)}
      if let context=selection.workbench {
        Text("\(selection.source) · \(selection.package) · \(selection.version ?? "") · \(context.digest)")
          .font(.caption.monospaced()).textSelection(.enabled)
        if let chat=context.chat {
          let name=store.chats.first(where:{$0.id==chat})?.title ?? chat
          if context.item.arguments=="slash" {
            Text(appText("extension_command_sheet.slash_command_link_chat_30de359e6", "\(name)")).font(.callout).foregroundStyle(.secondary)
          } else {
            Toggle(appText("extension_command_sheet.auxiliary_chat_workspace_43722ef28", "\(name)"),isOn:$attachChat).disabled(busy)
          }
        } else { Text(appText("extension_command_sheet.chats_workspace_attached_975cf81de")).font(.callout).foregroundStyle(.secondary) }
        Text(appText("extension_command_sheet.fill_non_confidential_paramete_2bc87bcfb"))
          .font(.caption).foregroundStyle(.orange)
      } else {
        Text(appText("extension_command_sheet.chat_d5384daf5", "\(store.selectedChat?.title ?? appText("extension_command_sheet.selection_1182c5454"))")).font(.callout).foregroundStyle(.secondary)
      }
      if selection.command.hasPrefix("slash:") {
        Text(appText("extension_command_sheet.command_arguments_570674fea")).font(.headline)
        TextEditor(text:$commandInput).font(.body).frame(height:110).padding(8).background(.quaternary.opacity(0.3),in:RoundedRectangle(cornerRadius:10)).disabled(busy).accessibilityLabel(appText("extension_command_sheet.command_arguments_570674fea"))
        Text(selection.command=="slash:checkpoint" ? appText("extension_command_sheet.example_note_before_note_1e0c05884") : selection.command=="slash:rewind" ? appText("extension_command_sheet.example_preview_check_point_nu_949fbd423") : appText("extension_command_sheet.fills_parameters_required_97779a6bc")).font(.caption).foregroundStyle(.secondary)
      } else {
        Text(appText("extension_command_sheet.parameters_json_objects_1bd2027c5")).font(.headline)
        if let guidance=selection.workbench?.item.guidance,!guidance.isEmpty {
          Text(guidance).font(.caption).textSelection(.enabled).lineLimit(3).help(guidance)
        }
        TextEditor(text:$arguments).font(.system(.body, design: .monospaced)).frame(height:140).border(.quaternary).disabled(busy)
      }
      HStack{Text(appText("extension_command_sheet.command_c207c4a40", "\(selection.command.hasPrefix("slash:") ? "/"+String(selection.command.dropFirst(6)):selection.command)")).font(.caption).foregroundStyle(.secondary);Spacer();if busy{ProgressView().controlSize(.small);Button(appText("common.stop")){cancel?.cancel()}}else{Button(appText("agent_collaboration.implementation_32c8d373a")){run()}.buttonStyle(.borderedProminent)}}
      if !error.isEmpty{Text(error).foregroundStyle(.red)}
      ScrollView{Text(result).font(.system(.body, design: .monospaced)).textSelection(.enabled).frame(maxWidth:.infinity,alignment:.leading)}
    }.padding(28).frame(width:720,height:600).onDisappear{cancel?.cancel()}
      .onAppear{if selection.command.hasPrefix("slash:"){arguments="{\"input\": \"\"}"}}
      .onChange(of:store.identityEpoch){_,_ in cancel?.cancel();dismiss()}
  }
  private func readableResult(_ value:JSONValue?)->String {
    guard let value else{return ""};var current=value
    if selection.workbench != nil,case .object(let fields)=value,case .bool(true)?=fields["hidden"] {
      return appText("extension_command_sheet.command_completed_return_79232948d")
    }
    if case .object(let fields)=current,let nested=fields["data"] {current=nested}
    if selection.command.hasPrefix("slash:"),case .object(let fields)=current,case .object(let outcome)?=fields["result"],case .string(let text)?=outcome["text"] {return text}
    return value.formatted
  }
  private func run(){
    let object:[String:Any]
    if selection.command.hasPrefix("slash:") {
      var input=commandInput;let prefix="/"+String(selection.command.dropFirst(6))
      if input==prefix {input=""}else if input.hasPrefix(prefix+" "){input=String(input.dropFirst(prefix.count+1))}
      guard input.utf8.count<=16_384 else{error=appText("extension_command_sheet.command_parameter_too_18c15dfa6");return};object=["input":input]
    } else {
      guard arguments.utf8.count<=131072,let data=arguments.data(using:.utf8),let parsed=(try? JSONSerialization.jsonObject(with:data)) as? [String:Any] else{error=appText("extension_command_sheet.enter_valid_json_object_97405cad7");return};object=parsed
    }
    var request:[String:Any]=["op":"extensions.command","source":selection.source,"package":selection.package,"command":selection.command,"arguments":object]
    if let context=selection.workbench {
      let current=store.selected ?? store.chats.first(where:{!$0.archived})?.id
      guard context.epoch==store.identityEpoch,current==context.chat,
            store.pluginClients.contains(where:{$0.ownerID==context.owner}) else {
        error=appText("extension_command_sheet.identity_chat_plugin_3aa395b93");return
      }
      request["op"]="extensions.workbenchCommand"
      request["configurationHash"]=context.configurationHash
      request["declarationHash"]=context.item.declarationHash
      request["digest"]=context.digest
      if let chat=context.chat,attachChat || context.item.arguments=="slash" { request["chat"]=chat }
    } else if let chat=store.selected {request["chat"]=chat}
    if let version=selection.version {request["version"]=version};if let instance=selection.instance {request["instance"]=instance}
    busy=true;error="";result="";let box=Callbacks();cancel=box
    store.extensionRequest(request,as:JSONValue.self,cancel:box){r in
      busy=false;cancel=nil;result=readableResult(r.data)
      if r.ok { error="" }
      else {
        switch r.error {
        case "stale_workbench_owner","workbench_command_changed","workbench_menu_unavailable":
          error=appText("extension_command_sheet.plugin_configuration_command_e10bfa505")
        case "invalid_workbench_arguments":
          error=appText("extension_command_sheet.parameters_do_match_public_920655c02")
        case "workbench_chat_unavailable":
          error=appText("extension_command_sheet.chats_busy_workspaces_bfd435f14")
        case "workbench_command_unconfirmed":
          error=appText("extension_command_sheet.order_unsuccessful_9e8b65551")
        default: error=extensionReason(r.error ?? appText("extension_command_sheet.extension_command_completed_15fe8fefa"))
        }
      }
      store.refreshThemes();store.reload();store.reloadProjects()
    }
  }
}
