import Foundation

public enum SwitchPackageKind: Equatable, Hashable, Sendable {
    case baseGame
    case update
    case dlc(index: Int)
    
    public var badgeLabel: String {
        switch self {
        case .baseGame: return "Ana Oyun"
        case .update: return "Güncelleme (Update)"
        case .dlc(let idx): return idx > 0 ? "DLC #\(idx)" : "Ek Paket (DLC)"
        }
    }
    
    public var sortOrder: Int {
        switch self {
        case .baseGame: return 0
        case .update: return 1
        case .dlc: return 2
        }
    }
    
    public var dlcIndex: Int {
        if case .dlc(let idx) = self { return idx }
        return 0
    }
}

public enum PackageInstallStatus: Equatable, Sendable {
    case pending
    case installing(progress: Double, speedBytesPerSec: Double)
    case completed
    case skipped(reason: String)
    case failed(error: String)
}

public struct SwitchGamePackageItem: Identifiable, Equatable, Sendable {
    public let id: UUID
    public let fileURL: URL
    public let fileName: String
    public let fileExtension: String     // nsp, nsz, xci, xcz
    public let fileSize: UInt64
    public let cleanTitle: String
    public let packageTitleId: String?   // Exact 16-hex ID of this package
    public let baseTitleId: String?      // 16-hex ID of the parent base game
    public let kind: SwitchPackageKind
    public let rawVersion: Int?          // e.g. 262144
    public let displayVersion: String?   // e.g. "1.0.4" (if present in filename)
    public var isSelected: Bool
    public var status: PackageInstallStatus
    public var note: String?
    
    public var formattedSize: String {
        ByteCountFormatter.string(fromByteCount: Int64(fileSize), countStyle: .file)
    }
    
    /// Safe filename for MTP `SendObjectInfo` (< 180 UTF-8 bytes, keeping extension intact).
    public var remoteSafeFileName: String {
        if fileName.utf8.count <= 180 {
            return fileName
        }
        let ext = fileURL.pathExtension
        let stem = String(fileURL.deletingPathExtension().lastPathComponent.prefix(120))
        if let tid = packageTitleId {
            return "\(stem) [\(tid)].\(ext)"
        }
        return "\(stem).\(ext)"
    }
}

/// Inspects Switch `.nsp`, `.nsz`, `.xci`, `.xcz` files via fast binary header parsing (`PFS0` / `HFS0`
/// `.tik` & `.cnmt.xml`) combined with filename metadata, then orders them `Base -> Update -> DLCs`.
public enum SwitchPackageParser {
    
    public static let supportedExtensions: Set<String> = ["nsp", "nsz", "xci", "xcz"]
    
    /// Scans one or more file/folder URLs and returns an ordered installation queue (`Base -> Update -> DLCs`).
    public static func scanURLs(_ urls: [URL]) -> [SwitchGamePackageItem] {
        let fm = FileManager.default
        var discoveredFiles: [URL] = []
        var seenPaths = Set<String>()
        
        for url in urls {
            let std = url.standardizedFileURL
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: std.path, isDirectory: &isDir) else { continue }
            
            if isDir.boolValue {
                if let enumerator = fm.enumerator(
                    at: std,
                    includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey],
                    options: [.skipsHiddenFiles, .skipsPackageDescendants]
                ) {
                    for case let fileURL as URL in enumerator {
                        let name = fileURL.lastPathComponent
                        if name.hasPrefix(".") || name.hasPrefix("._") { continue }
                        let ext = fileURL.pathExtension.lowercased()
                        if supportedExtensions.contains(ext) {
                            let p = fileURL.standardizedFileURL.path
                            if seenPaths.insert(p).inserted {
                                discoveredFiles.append(fileURL)
                            }
                        }
                    }
                }
            } else {
                let name = std.lastPathComponent
                if !name.hasPrefix("._") && supportedExtensions.contains(std.pathExtension.lowercased()) {
                    if seenPaths.insert(std.path).inserted {
                        discoveredFiles.append(std)
                    }
                }
            }
        }
        
        var items = discoveredFiles.compactMap { inspectFile($0) }
        
        // Sort cleanly: group by baseTitleId (or title), then Base -> Update -> DLC #1..N -> rawVersion
        items.sort { a, b in
            let groupA = a.baseTitleId ?? a.cleanTitle.lowercased()
            let groupB = b.baseTitleId ?? b.cleanTitle.lowercased()
            if groupA != groupB {
                return groupA < groupB
            }
            if a.kind.sortOrder != b.kind.sortOrder {
                return a.kind.sortOrder < b.kind.sortOrder
            }
            if a.kind.dlcIndex != b.kind.dlcIndex {
                return a.kind.dlcIndex < b.kind.dlcIndex
            }
            let verA = a.rawVersion ?? 0
            let verB = b.rawVersion ?? 0
            if verA != verB {
                return verA < verB
            }
            return a.fileName.localizedCaseInsensitiveCompare(b.fileName) == .orderedAscending
        }
        
        // If multiple Update packages exist for the same base game, auto-select only the highest version
        var highestUpdateIndexByBase: [String: Int] = [:]
        for (idx, item) in items.enumerated() where item.kind == .update {
            guard let baseTid = item.baseTitleId else { continue }
            if let prevIdx = highestUpdateIndexByBase[baseTid] {
                let prevVer = items[prevIdx].rawVersion ?? -1
                let curVer = item.rawVersion ?? -1
                if curVer >= prevVer {
                    items[prevIdx].isSelected = false
                    items[prevIdx].note = "Klasörde daha güncel bir Update bulunduğu için otomatik devre dışı bırakıldı"
                    highestUpdateIndexByBase[baseTid] = idx
                } else {
                    items[idx].isSelected = false
                    items[idx].note = "Klasörde daha güncel bir Update bulunduğu için otomatik devre dışı bırakıldı"
                }
            } else {
                highestUpdateIndexByBase[baseTid] = idx
            }
        }
        
        return items
    }
    
    public static func inspectFile(_ url: URL) -> SwitchGamePackageItem? {
        let fm = FileManager.default
        guard let attrs = try? fm.attributesOfItem(atPath: url.path),
              let fileSize = (attrs[.size] as? NSNumber)?.uint64Value,
              fileSize > 0 else {
            return nil
        }
        
        let fileName = url.lastPathComponent
        let ext = url.pathExtension.lowercased()
        let stem = url.deletingPathExtension().lastPathComponent
        
        let binaryMeta = inspectBinaryHeader(url: url, ext: ext)
        let nameMeta = inspectFileName(stem: stem)
        
        let resolvedPkgTid = binaryMeta.titleId ?? nameMeta.titleId
        let resolvedRawVer = binaryMeta.rawVersion ?? nameMeta.rawVersion
        let resolvedDispVer = nameMeta.displayVersion
        
        let (kind, baseTid) = classifyTitleIdAndKind(
            pkgTid: resolvedPkgTid,
            explicitBinaryKind: binaryMeta.kind,
            nameHintKind: nameMeta.kindHint
        )
        
        return SwitchGamePackageItem(
            id: UUID(),
            fileURL: url,
            fileName: fileName,
            fileExtension: ext,
            fileSize: fileSize,
            cleanTitle: nameMeta.cleanTitle.isEmpty ? stem : nameMeta.cleanTitle,
            packageTitleId: resolvedPkgTid,
            baseTitleId: baseTid,
            kind: kind,
            rawVersion: resolvedRawVer,
            displayVersion: resolvedDispVer,
            isSelected: true,
            status: .pending,
            note: nil
        )
    }
    
    // MARK: - Binary Header Inspection (PFS0 for NSP/NSZ, HFS0 for XCI/XCZ)
    
    private struct BinaryHeaderMeta {
        var titleId: String? = nil
        var rawVersion: Int? = nil
        var kind: SwitchPackageKind? = nil
    }
    
    private static func inspectBinaryHeader(url: URL, ext: String) -> BinaryHeaderMeta {
        guard let handle = try? FileHandle(forReadingFrom: url) else {
            return BinaryHeaderMeta()
        }
        defer { try? handle.close() }
        
        if ext == "nsp" || ext == "nsz" {
            return inspectPFS0(handle: handle)
        } else if ext == "xci" || ext == "xcz" {
            return inspectXCI(handle: handle)
        }
        return BinaryHeaderMeta()
    }
    
    private static func inspectPFS0(handle: FileHandle) -> BinaryHeaderMeta {
        var meta = BinaryHeaderMeta()
        guard let hdr = try? handle.read(upToCount: 16), hdr.count == 16 else { return meta }
        // "PFS0" = 0x30534650 little-endian
        guard hdr[0] == 0x50, hdr[1] == 0x46, hdr[2] == 0x53, hdr[3] == 0x30 else { return meta }
        
        let numEntries = Int(hdr.leU32(at: 4))
        let strTableSize = Int(hdr.leU32(at: 8))
        guard numEntries > 0, numEntries <= 4096, strTableSize > 0, strTableSize <= 262_144 else {
            return meta
        }
        
        let entryTableBytes = numEntries * 24
        guard let tables = try? handle.read(upToCount: entryTableBytes + strTableSize),
              tables.count == entryTableBytes + strTableSize else {
            return meta
        }
        
        let dataBaseOffset = UInt64(16 + entryTableBytes + strTableSize)
        let strBase = entryTableBytes
        
        struct PFS0Entry {
            let dataOffset: UInt64
            let dataSize: UInt64
            let name: String
        }
        
        var entries: [PFS0Entry] = []
        for i in 0..<numEntries {
            let eOff = i * 24
            let dOffset = tables.leU64(at: eOff)
            let dSize = tables.leU64(at: eOff + 8)
            let strOff = Int(tables.leU32(at: eOff + 16))
            guard strOff >= 0 && strOff < strTableSize else { continue }
            
            var end = strBase + strOff
            let maxEnd = strBase + strTableSize
            while end < maxEnd && tables[end] != 0 {
                end += 1
            }
            let nameData = tables.subdata(in: (strBase + strOff)..<end)
            if let name = String(data: nameData, encoding: .utf8) {
                entries.append(PFS0Entry(dataOffset: dOffset, dataSize: dSize, name: name))
            }
        }
        
        // 1. Check `.cnmt.xml` if present (gives TitleID + exact raw Version + exact Type!)
        if let xmlEntry = entries.first(where: { $0.name.lowercased().hasSuffix(".cnmt.xml") && $0.dataSize > 0 && $0.dataSize <= 65_536 }) {
            if (try? handle.seek(toOffset: dataBaseOffset + xmlEntry.dataOffset)) != nil,
               let xmlData = try? handle.read(upToCount: Int(xmlEntry.dataSize)),
               let xmlStr = String(data: xmlData, encoding: .utf8) {
                if let idStr = extractXMLTag("Id", from: xmlStr),
                   let hex = extractFirst16Hex(from: idStr) {
                    meta.titleId = hex
                }
                if let verStr = extractXMLTag("Version", from: xmlStr),
                   let vInt = Int(verStr.trimmingCharacters(in: .whitespacesAndNewlines)) {
                    meta.rawVersion = vInt
                }
                if let typeStr = extractXMLTag("Type", from: xmlStr)?.lowercased() {
                    if typeStr.contains("patch") || typeStr.contains("update") {
                        meta.kind = .update
                    } else if typeStr.contains("addon") {
                        meta.kind = .dlc(index: 0)
                    } else if typeStr.contains("application") {
                        meta.kind = .baseGame
                    }
                }
            }
        }
        
        // 2. Check `.tik` filename (`<32-hex RightsId>.tik` -> first 16 hex chars = TitleID!)
        if meta.titleId == nil {
            for e in entries where e.name.lowercased().hasSuffix(".tik") {
                let stem = URL(fileURLWithPath: e.name).deletingPathExtension().lastPathComponent
                if stem.count >= 16 {
                    let prefix16 = String(stem.prefix(16))
                    if prefix16.allSatisfy(\.isHexDigit) {
                        meta.titleId = prefix16.uppercased()
                        break
                    }
                }
            }
        }
        
        return meta
    }
    
    private static func inspectXCI(handle: FileHandle) -> BinaryHeaderMeta {
        var meta = BinaryHeaderMeta()
        guard (try? handle.seek(toOffset: 0x100)) != nil,
              let hdr = try? handle.read(upToCount: 0x100),
              hdr.count >= 0x40 else {
            return meta
        }
        // "HEAD" at 0x100
        guard hdr[0] == 0x48, hdr[1] == 0x45, hdr[2] == 0x41, hdr[3] == 0x44 else {
            return meta
        }
        let hfs0Offset = hdr.leU64(at: 0x30)
        let hfs0HeaderSize = hdr.leU64(at: 0x38)
        guard hfs0Offset > 0, hfs0HeaderSize >= 16, hfs0HeaderSize <= 262_144 else {
            return meta
        }
        
        guard let rootPartitions = readHFS0Entries(handle: handle, offset: hfs0Offset, maxHeaderRead: Int(hfs0HeaderSize)) else {
            return meta
        }
        
        if let securePart = rootPartitions.first(where: { $0.name.lowercased() == "secure" }),
           let secureFiles = readHFS0Entries(handle: handle, offset: securePart.absDataOffset, maxHeaderRead: 262_144) {
            // In multi-content XCI, prefer Base Application TitleID (`& 0x1FFF == 0`) if present
            var candidateIds: [String] = []
            for f in secureFiles where f.name.lowercased().hasSuffix(".tik") {
                let stem = URL(fileURLWithPath: f.name).deletingPathExtension().lastPathComponent
                if stem.count >= 16 {
                    let prefix16 = String(stem.prefix(16))
                    if prefix16.allSatisfy(\.isHexDigit) {
                        candidateIds.append(prefix16.uppercased())
                    }
                }
            }
            if let baseId = candidateIds.first(where: { (UInt64($0, radix: 16) ?? 1) & 0x1FFF == 0 }) {
                meta.titleId = baseId
                meta.kind = .baseGame
            } else if let first = candidateIds.first {
                meta.titleId = first
            }
        }
        return meta
    }
    
    private struct HFS0Item {
        let absDataOffset: UInt64
        let dataSize: UInt64
        let name: String
    }
    
    private static func readHFS0Entries(handle: FileHandle, offset: UInt64, maxHeaderRead: Int) -> [HFS0Item]? {
        guard (try? handle.seek(toOffset: offset)) != nil,
              let buf = try? handle.read(upToCount: maxHeaderRead),
              buf.count >= 16,
              buf[0] == 0x48, buf[1] == 0x46, buf[2] == 0x53, buf[3] == 0x30 else {
            return nil
        }
        let numEntries = Int(buf.leU32(at: 4))
        let strTableSize = Int(buf.leU32(at: 8))
        let entryTableBytes = numEntries * 64
        let totalHdr = 16 + entryTableBytes + strTableSize
        guard numEntries > 0, numEntries <= 2048, totalHdr <= buf.count else {
            return nil
        }
        
        let dataBase = offset + UInt64(totalHdr)
        let strBase = 16 + entryTableBytes
        var out: [HFS0Item] = []
        for i in 0..<numEntries {
            let eOff = 16 + i * 64
            let dOff = buf.leU64(at: eOff)
            let dSize = buf.leU64(at: eOff + 8)
            let strOff = Int(buf.leU32(at: eOff + 16))
            guard strOff >= 0 && strOff < strTableSize else { continue }
            var end = strBase + strOff
            let limit = strBase + strTableSize
            while end < limit && buf[end] != 0 { end += 1 }
            if let name = String(data: buf.subdata(in: (strBase + strOff)..<end), encoding: .utf8) {
                out.append(HFS0Item(absDataOffset: dataBase + dOff, dataSize: dSize, name: name))
            }
        }
        return out
    }
    
    // MARK: - Filename Metadata Inspection
    
    private struct FileNameMeta {
        var cleanTitle: String = ""
        var titleId: String? = nil
        var rawVersion: Int? = nil
        var displayVersion: String? = nil
        var kindHint: SwitchPackageKind? = nil
    }
    
    private static func inspectFileName(stem: String) -> FileNameMeta {
        var meta = FileNameMeta()
        meta.titleId = extractFirst16Hex(from: stem)
        
        // Inspect bracketed & parenthesized tags: [v262144], [1.0.4], [UPD], [DLC], (v1.0.4)
        if let tagRegex = try? NSRegularExpression(pattern: "[\\[\\(]([^\\]\\)]+)[\\]\\)]") {
            let ns = stem as NSString
            let matches = tagRegex.matches(in: stem, range: NSRange(location: 0, length: ns.length))
            for m in matches {
                let tok = ns.substring(with: m.range(at: 1)).trimmingCharacters(in: .whitespaces)
                let upper = tok.uppercased()
                
                if upper == "UPD" || upper == "UPDATE" || upper == "PATCH" {
                    meta.kindHint = .update
                } else if upper == "DLC" || upper.hasPrefix("DLC ") || upper.hasPrefix("DLC#") {
                    meta.kindHint = .dlc(index: 0)
                } else if upper == "BASE" {
                    meta.kindHint = .baseGame
                } else if upper.hasPrefix("V") && upper.dropFirst().allSatisfy(\.isNumber) {
                    if let vInt = Int(upper.dropFirst()) {
                        meta.rawVersion = vInt
                    }
                } else if tok.contains(".") {
                    var cand = tok
                    if cand.hasPrefix("v") || cand.hasPrefix("V") { cand.removeFirst() }
                    cand = cand.trimmingCharacters(in: .whitespaces)
                    if cand.split(separator: ".").count >= 2 && cand.allSatisfy({ $0.isNumber || $0 == "." || $0 == "-" }) {
                        meta.displayVersion = cand
                    }
                }
            }
            
            let stripped = tagRegex.stringByReplacingMatches(in: stem, range: NSRange(location: 0, length: ns.length), withTemplate: " ")
            meta.cleanTitle = stripped
                .replacingOccurrences(of: "_", with: " ")
                .components(separatedBy: .whitespaces)
                .filter { !$0.isEmpty }
                .joined(separator: " ")
        } else {
            meta.cleanTitle = stem
        }
        
        // Also check unbracketed `v1.0.4` in stem if displayVersion wasn't inside brackets
        if meta.displayVersion == nil,
           let verRegex = try? NSRegularExpression(pattern: "(?i)\\bv?(\\d+\\.\\d+(?:\\.\\d+)+)\\b") {
            let ns = meta.cleanTitle as NSString
            if let m = verRegex.firstMatch(in: meta.cleanTitle, range: NSRange(location: 0, length: ns.length)) {
                meta.displayVersion = ns.substring(with: m.range(at: 1))
            }
        }
        
        if meta.kindHint == nil {
            let lower = stem.lowercased()
            if lower.contains("update") || lower.contains("[upd]") {
                meta.kindHint = .update
            } else if lower.contains("dlc") {
                meta.kindHint = .dlc(index: 0)
            }
        }
        
        return meta
    }
    
    private static func classifyTitleIdAndKind(
        pkgTid: String?,
        explicitBinaryKind: SwitchPackageKind?,
        nameHintKind: SwitchPackageKind?
    ) -> (SwitchPackageKind, String?) {
        guard let tidHex = pkgTid, let tidVal = UInt64(tidHex, radix: 16) else {
            return (explicitBinaryKind ?? nameHintKind ?? .baseGame, nil)
        }
        
        let suffix13 = tidVal & 0x1FFF
        if explicitBinaryKind == .update || suffix13 == 0x800 {
            let baseVal = tidVal & ~0xFFF
            return (.update, String(format: "%016llX", baseVal))
        }
        if suffix13 > 0x1000 || (explicitBinaryKind != nil && explicitBinaryKind != .baseGame) {
            let idx = suffix13 > 0x1000 ? Int(suffix13 - 0x1000) : 0
            let baseVal = tidVal & ~0x1FFF
            return (.dlc(index: idx), String(format: "%016llX", baseVal))
        }
        return (.baseGame, tidHex.uppercased())
    }
    
    private static func extractFirst16Hex(from text: String) -> String? {
        guard let regex = try? NSRegularExpression(pattern: "(?<![0-9A-Fa-f])([0-9A-Fa-f]{16})(?![0-9A-Fa-f])") else {
            return nil
        }
        let ns = text as NSString
        guard let match = regex.firstMatch(in: text, range: NSRange(location: 0, length: ns.length)),
              match.numberOfRanges >= 2 else {
            return nil
        }
        return ns.substring(with: match.range(at: 1)).uppercased()
    }
    
    private static func extractXMLTag(_ tag: String, from xml: String) -> String? {
        guard let open = xml.range(of: "<\(tag)>", options: .caseInsensitive),
              let close = xml.range(of: "</\(tag)>", options: .caseInsensitive, range: open.upperBound..<xml.endIndex) else {
            return nil
        }
        return String(xml[open.upperBound..<close.lowerBound]).trimmingCharacters(in: .whitespacesAndNewlines)
    }
}

private extension Data {
    func leU32(at offset: Int) -> UInt32 {
        let i = startIndex + offset
        return UInt32(self[i])
            | (UInt32(self[i + 1]) << 8)
            | (UInt32(self[i + 2]) << 16)
            | (UInt32(self[i + 3]) << 24)
    }
    
    func leU64(at offset: Int) -> UInt64 {
        UInt64(leU32(at: offset)) | (UInt64(leU32(at: offset + 4)) << 32)
    }
}
