// The executable fixture runs the same macros as the library. Use the public parser and expansion APIs
// so it needs neither a package dependency nor another process.
import Foundation
import SwiftDiagnostics
import SwiftParser
import SwiftSyntax
import SwiftSyntaxMacroExpansion
import SwiftSyntaxMacros

private typealias Object = [String: Any]
private let implementations: [Macro.Type] = [
    Str.self, Warn.self, Fail.self, Uniq.self, Loc.self, Fn.self,
    Mem.self, Peer.self, Acc.self, Every.self, Ext.self, Bod.self
]

private struct Input: Decodable {
    struct Reference: Decodable { var moduleName, typeName: String }
    struct Piece: Decodable {
        struct Location: Decodable { var fileID, fileName: String; var line, column, offset: Int }
        var source: String
        var decl: DeclSyntax {
            var parser = Parser(source)
            return DeclSyntax.parse(from: &parser)
        }
        var location: Location
    }
    var macro: Reference
    var macroRole, discriminator: String
    var syntax, declSyntax, attributeSyntax, parentDeclSyntax, extendedTypeSyntax, conformanceListSyntax: Piece?
    var lexicalContext: [Piece]
}

private struct Request: Decodable {
    struct Capability: Decodable {}
    var getCapability: Capability?
    var expandAttachedMacro, expandFreestandingMacro: Input?
}

private extension Input {
    func expand() -> Object? {
        let roles: [String: MacroRole] = [
            "expression": .expression, "declaration": .declaration, "peer": .peer, "body": .body,
            "member": .member, "memberAttribute": .memberAttribute, "accessor": .accessor, "extension": .extension
        ]
        guard macro.moduleName == "Demo", let role = roles[macroRole],
              let definition = implementations.first(where: { String(describing: $0) == macro.typeName }),
              let location = (syntax ?? attributeSyntax)?.location else { return nil }
        let parents = lexicalContext.map { Syntax($0.decl) }
        let context: BasicMacroExpansionContext
        let source: String?
        if let syntax {
            // Keep the location of the macro in its file when parsing its isolated source fragment.
            guard location.line > 0, location.column > 0 else { return nil }
            let prefix = String(repeating: "\n", count: location.line - 1) + String(repeating: " ", count: location.column - 1)
            let file = Parser.parse(source: prefix + syntax.source)
            let name = location.fileID.split(separator: "/").first.map(String.init) ?? ""
            context = BasicMacroExpansionContext(lexicalContext: parents, expansionDiscriminator: discriminator,
                sourceFiles: [file: .init(moduleName: name, fullFilePath: location.fileName)])
            guard let item = file.statements.first?.item else { return nil }
            if let expr = item.as(MacroExpansionExprSyntax.self) {
                source = expandFreestandingMacro(definition: definition, macroRole: role, node: expr, in: context)
            } else if let decl = item.as(MacroExpansionDeclSyntax.self) {
                source = expandFreestandingMacro(definition: definition, macroRole: role, node: decl, in: context)
            } else { return nil }
        } else {
            guard let attributeSyntax, let declSyntax else { return nil }
            context = BasicMacroExpansionContext(lexicalContext: parents, expansionDiscriminator: discriminator)
            var parser = Parser(attributeSyntax.source)
            let attribute = AttributeSyntax.parse(from: &parser)
            let extended = extendedTypeSyntax.map { piece in
                var parser = Parser(piece.source)
                return TypeSyntax.parse(from: &parser)
            }
            let protocols = conformanceListSyntax?.decl.as(StructDeclSyntax.self)?.inheritanceClause?.inheritedTypes
            source = expandAttachedMacro(definition: definition, macroRole: role, attributeNode: attribute,
                node: declSyntax.decl, parentDeclNode: parentDeclSyntax?.decl, extendedType: extended,
                conformanceList: protocols, in: context)
        }
        let diagnostics: [Object] = context.diagnostics.map {
            ["severity": String(describing: $0.diagMessage.severity), "message": $0.message,
             "position": ["fileName": location.fileName, "offset": location.offset] as Object,
             "notes": [], "fixIts": [], "highlights": []]
        }
        var result: Object = ["diagnostics": diagnostics]
        result["expandedSource"] = source
        return result
    }
}

@_cdecl("plugin_expand")
func pluginExpand(_ bytes: UnsafeRawPointer, _ size: Int) -> UnsafeMutablePointer<CChar>? {
    guard let request = try? JSONDecoder().decode(Request.self, from: Data(bytes: bytes, count: size)) else { return nil }
    let reply: Object
    if let input = request.expandFreestandingMacro ?? request.expandAttachedMacro, let result = input.expand() {
        reply = ["expandMacroResult": result]
    } else if request.getCapability != nil {
        reply = ["getCapabilityResult": ["capability": ["protocolVersion": 7]]]
    } else { return nil }
    guard let answer = try? JSONSerialization.data(withJSONObject: reply) else { return nil }
    return strdup(String(decoding: answer, as: UTF8.self))
}
