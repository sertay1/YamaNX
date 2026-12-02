import Foundation

/// Fallback backend when Switch SD card is mounted directly on macOS via Hekate USB Mass Storage
/// or an SD card reader (`/Volumes/<VolumeName>/atmosphere`).
public final class SDVolumeService: SwitchBackend, @unchecked Sendable {
    
    private var volumeURL: URL?
    private var volumeName: String = ""
    
    public init(volumeURL: URL? = nil) {
        if let url = volumeURL {
            self.volumeURL = url
            self.volumeName = url.lastPathComponent
        }
    }
    
    public var isConnected: Bool {
        guard let url = volumeURL else { return false }
        return FileManager.default.fileExists(atPath: url.appendingPathComponent("atmosphere").path)
    }
    
    public func disconnect() {
        volumeURL = nil
        volumeName = ""
    }
    
    /// Auto-detects any mounted volume in `/Volumes` containing an `atmosphere` folder.
    public static func detectMountedSwitchSD() -> URL? {
        let fm = FileManager.default
        let volumesRoot = URL(fileURLWithPath: "/Volumes")
        guard let items = try? fm.contentsOfDirectory(at: volumesRoot, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]) else {
            return nil
        }
        for vol in items {
            var isDir: ObjCBool = false
            let atmo = vol.appendingPathComponent("atmosphere")
            if fm.fileExists(atPath: atmo.path, isDirectory: &isDir), isDir.boolValue {
                return vol
            }
        }
        return nil
    }
    
    public func setVolume(_ url: URL) {
        self.volumeURL = url
        self.volumeName = url.lastPathComponent
    }
    
    public func scanInventory(knownPatchTitleIds: Set<String>) async throws -> SwitchInventorySnapshot {
        guard let root = volumeURL, isConnected else {
            throw SwitchTransferError.deviceNotConnected
        }
        let fm = FileManager.default
        
        let attrs = try? fm.attributesOfFileSystem(forPath: root.path)
        let freeBytes = (attrs?[.systemFreeSize] as? NSNumber)?.uint64Value ?? 0
        let totalBytes = (attrs?[.systemSize] as? NSNumber)?.uint64Value ?? 0
        
        var patches: [String: PatchInstallState] = [:]
        let contentsURL = root.appendingPathComponent("atmosphere/contents")
        if let dirs = try? fm.contentsOfDirectory(at: contentsURL, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]) {
            for dir in dirs {
                let name = dir.lastPathComponent
                guard name.count == 16, name.allSatisfy(\.isHexDigit) else { continue }
                let tid = name.uppercased()
                let manifest = dir.appendingPathComponent("YamaNX_manifest.txt")
                if fm.fileExists(atPath: manifest.path) {
                    patches[tid] = .installedWithManifest
                } else if fm.fileExists(atPath: dir.appendingPathComponent("romfs").path) ||
                          fm.fileExists(atPath: dir.appendingPathComponent("exefs").path) {
                    patches[tid] = .installedManual
                }
            }
        }
        
        let warnings = [
            "SD Kart (Hekate UMS / Kart Okuyucu) modunda bağlandınız. Konsolda yüklü oyunların tam listesi ve aktif güncelleme sürümleri yalnızca DBI > Run MTP responder modunda okunabilir."
        ]
        
        return SwitchInventorySnapshot(
            mode: .sdVolume(volumeName: volumeName, volumeURL: root),
            sdFreeBytes: freeBytes,
            sdTotalBytes: totalBytes,
            nandFreeBytes: 0,
            supportsSDGameInstall: false,
            supportsNANDGameInstall: false,
            installedGames: [:],
            installedGameNamesFallback: [],
            installedPatches: patches,
            warnings: warnings
        )
    }
    
    public func installStagedBundle(
        _ bundle: StagedPatchBundle,
        cancellation: TransferCancellationToken,
        progress: @escaping @Sendable (Double, String) -> Void
    ) async throws {
        guard let root = volumeURL, isConnected else {
            throw SwitchTransferError.deviceNotConnected
        }
        let fm = FileManager.default
        
        // Clean previous installation if present
        try? await uninstallPatch(titleId: bundle.titleId, progress: { _ in })
        
        let orderedFiles = bundle.files.sorted { a, b in
            let aIsManifest = a.sdRelativePath.lowercased().hasSuffix("yamanx_manifest.txt")
            let bIsManifest = b.sdRelativePath.lowercased().hasSuffix("yamanx_manifest.txt")
            if aIsManifest != bIsManifest { return !aIsManifest }
            return a.sdRelativePath < b.sdRelativePath
        }
        
        let total = max(orderedFiles.count, 1)
        for (idx, file) in orderedFiles.enumerated() {
            if cancellation.isCancelled { throw SwitchTransferError.cancelled }
            let dest = root.appendingPathComponent(file.sdRelativePath)
            try fm.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            if fm.fileExists(atPath: dest.path) {
                try fm.removeItem(at: dest)
            }
            progress(Double(idx) / Double(total), "SD karta kopyalanıyor: \(dest.lastPathComponent)")
            try fm.copyItem(at: file.localURL, to: dest)
        }
        progress(1.0, "Kurulum tamamlandı!")
    }
    
    public func uninstallPatch(
        titleId: String,
        progress: @escaping @Sendable (String) -> Void
    ) async throws {
        guard let root = volumeURL, isConnected else {
            throw SwitchTransferError.deviceNotConnected
        }
        let fm = FileManager.default
        let tid = titleId.uppercased()
        let titleDir = root.appendingPathComponent("atmosphere/contents/\(tid)")
        let manifestURL = titleDir.appendingPathComponent("YamaNX_manifest.txt")
        
        if fm.fileExists(atPath: manifestURL.path),
           let content = try? String(contentsOf: manifestURL, encoding: .utf8) {
            progress("Manifest üzerinden yama dosyaları kaldırılıyor...")
            var dirsToClean = Set<URL>()
            for rawLine in content.components(separatedBy: .newlines) {
                var rel = rawLine.trimmingCharacters(in: .whitespacesAndNewlines)
                guard !rel.isEmpty else { continue }
                if rel.lowercased().hasPrefix("sdmc:/") { rel = String(rel.dropFirst(6)) }
                let fileURL = root.appendingPathComponent(rel)
                try? fm.removeItem(at: fileURL)
                var parent = fileURL.deletingLastPathComponent()
                while parent.path.count > root.appendingPathComponent("atmosphere").path.count {
                    dirsToClean.insert(parent)
                    parent = parent.deletingLastPathComponent()
                }
            }
            try? fm.removeItem(at: manifestURL)
            try? fm.removeItem(at: titleDir.appendingPathComponent("romfs_metadata.bin"))
            for dir in dirsToClean.sorted(by: { $0.path.count > $1.path.count }) {
                if let items = try? fm.contentsOfDirectory(atPath: dir.path), items.isEmpty {
                    try? fm.removeItem(at: dir)
                }
            }
        } else {
            try? fm.removeItem(at: titleDir.appendingPathComponent("romfs"))
            try? fm.removeItem(at: titleDir.appendingPathComponent("exefs"))
            try? fm.removeItem(at: titleDir.appendingPathComponent("romfs_metadata.bin"))
            try? fm.removeItem(at: root.appendingPathComponent("atmosphere/exefs_patches/YamaNX_\(tid)"))
        }
        
        if let remaining = try? fm.contentsOfDirectory(atPath: titleDir.path), remaining.isEmpty {
            try? fm.removeItem(at: titleDir)
        }
    }
    
    public func installGamePackage(
        localURL: URL,
        remoteFileName: String,
        fileSize: UInt64,
        destination: GameInstallDestination,
        cancellation: TransferCancellationToken,
        progress: @escaping @Sendable (UInt64, UInt64, Double) -> Void
    ) async throws {
        throw SwitchTransferError.mtpError("Oyun paketlerinin (.nsp / .nsz / .xci / .xcz) doğrudan kurulumu yalnızca Switch'te DBI → Run MTP responder açıkken yapılabilir.")
    }
}
