import SwiftSyntax
import SwiftSyntaxMacros
import SwiftSyntaxBuilder
import SwiftDiagnostics
struct Msg: DiagnosticMessage { var message: String; var severity: DiagnosticSeverity; var diagnosticID: MessageID { MessageID(domain: "Demo", id: message) } }
public struct Str: ExpressionMacro { public static func expansion(of n: some FreestandingMacroExpansionSyntax, in c: some MacroExpansionContext) throws -> ExprSyntax {
  let a = n.arguments.first!.expression; return "(\(a), \(literal: a.description))" } }
public struct Warn: ExpressionMacro { public static func expansion(of n: some FreestandingMacroExpansionSyntax, in c: some MacroExpansionContext) throws -> ExprSyntax {
  c.diagnose(Diagnostic(node: Syntax(n), message: Msg(message: "careful", severity: .warning))); return "1" } }
public struct Fail: ExpressionMacro { public static func expansion(of n: some FreestandingMacroExpansionSyntax, in c: some MacroExpansionContext) throws -> ExprSyntax {
  throw DiagnosticsError(diagnostics: [Diagnostic(node: Syntax(n), message: Msg(message: "broken", severity: .error))]) } }
public struct Uniq: ExpressionMacro { public static func expansion(of n: some FreestandingMacroExpansionSyntax, in c: some MacroExpansionContext) throws -> ExprSyntax {
  let u = c.makeUniqueName("x"); return "{ let \(u) = \(n.arguments.first!.expression); return \(u) + \(u) }()" } }
public struct Loc: ExpressionMacro { public static func expansion(of n: some FreestandingMacroExpansionSyntax, in c: some MacroExpansionContext) throws -> ExprSyntax {
  let l = c.location(of: n)!; return "(\(l.file), \(l.line), #line, #fileID, #function, \(literal: c.lexicalContext.count))" } }
public struct Fn: DeclarationMacro { public static func expansion(of n: some FreestandingMacroExpansionSyntax, in c: some MacroExpansionContext) throws -> [DeclSyntax] {
  let s = n.arguments.first!.expression.as(StringLiteralExprSyntax.self)!.representedLiteralValue!; return ["static func \(raw: s)() -> Int { 42 }", "struct Made { var v = 1 }"] } }
public struct Mem: MemberMacro { public static func expansion(of a: AttributeSyntax, providingMembersOf d: some DeclGroupSyntax, conformingTo p: [TypeSyntax], in c: some MacroExpansionContext) throws -> [DeclSyntax] {
  ["var made: Int { 7 }", "init(z: Int) { self.a = z }", "enum Keys { case k }"] } }
public struct Peer: PeerMacro { public static func expansion(of a: AttributeSyntax, providingPeersOf d: some DeclSyntaxProtocol, in c: some MacroExpansionContext) throws -> [DeclSyntax] {
  let f = d.cast(FunctionDeclSyntax.self); let u = c.makeUniqueName(f.name.text); return ["func \(raw: f.name.text)Twice() -> Int { \(raw: f.name.text)() * 2 }", "private func \(u)() {}"] } }
public struct Acc: AccessorMacro { public static func expansion(of a: AttributeSyntax, providingAccessorsOf d: some DeclSyntaxProtocol, in c: some MacroExpansionContext) throws -> [AccessorDeclSyntax] {
  ["get { store[\"k\"] ?? 0 }", "set { store[\"k\"] = newValue }"] } }
public struct Every: MemberAttributeMacro { public static func expansion(of a: AttributeSyntax, attachedTo d: some DeclGroupSyntax, providingAttributesFor m: some DeclSyntaxProtocol, in c: some MacroExpansionContext) throws -> [AttributeSyntax] {
  m.is(VariableDeclSyntax.self) && !m.description.contains("store") ? ["@Acc"] : [] } }
public struct Ext: ExtensionMacro { public static func expansion(of a: AttributeSyntax, attachedTo d: some DeclGroupSyntax, providingExtensionsOf t: some TypeSyntaxProtocol, conformingTo p: [TypeSyntax], in c: some MacroExpansionContext) throws -> [ExtensionDeclSyntax] {
  p.isEmpty ? [] : [try ExtensionDeclSyntax("extension \(t.trimmed): Tagged { static var tag: String { \(literal: t.trimmedDescription) } }")] } }
public struct Bod: BodyMacro { public static func expansion(of a: AttributeSyntax, providingBodyFor d: some DeclSyntaxProtocol & WithOptionalCodeBlockSyntax, in c: some MacroExpansionContext) throws -> [CodeBlockItemSyntax] {
  ["print(\"enter\")"] + (d.body.map { ["return \($0.statements)"] } ?? ["return 0"]) } }
