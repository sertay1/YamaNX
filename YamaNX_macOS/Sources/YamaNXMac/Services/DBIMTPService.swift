import Foundation
import CLibMTP

/// Thread-safe, serial-queue libmtp client tailored for Nintendo Switch DBI MTP Responder.
/// Uses `LIBMTP_Open_Raw_Device_Uncached` so large SD cards connect in ~100ms without full-card indexing.
public final class DBIMTPService: SwitchBackend, @unchecked Sendable {
    
    private static let rootParentId: UInt32 = 0xFFFF_FFFF
    
    private let queue = DispatchQueue(label: "com.sertay.yamanx.mtp.serial", qos: .userInitiated)
    private var device: OpaquePointer? = nil
    private var deviceName: String = "Nintendo Switch"
    private var sdStorageId: UInt32 = 0
    private var installedGamesStorageId: UInt32? = nil
    private var savesStorageId: UInt32? = nil
    private var sdInstallStorageId: UInt32? = nil
    private var nandInstallStorageId: UInt32? = nil
    private var sdFreeBytes: UInt64 = 0
    private var sdTotalBytes: UInt64 = 0
    private var nandFreeBytes: UInt64 = 0
    
    public init() {}
    
    deinit {
        if let dev = device {
            ynx_mtp_close(dev)
            device = nil
        }
    }
    
    public var isConnected: Bool {
        queue.sync { device != nil }
    }
    
    public func disconnect() {
        queue.sync {
            if let dev = device {
                ynx_mtp_close(dev)
                device = nil
            }
            sdStorageId = 0
            installedGamesStorageId = nil
            savesStorageId = nil
            sdInstallStorageId = nil
            nandInstallStorageId = nil
        }
    }
    
    /// Connects to Switch in DBI MTP Responder mode. Automatically handles conflicting MTP processes if enabled.
    public func connect(autoCloseConflicts: Bool) async throws {
        try await runOnQueue {
            if let existing = self.device {
                ynx_mtp_close(existing)
                self.device = nil
            }
            
            if autoCloseConflicts {
                USBConflictHelper.terminateConflictingApps(includePTPCameraDaemon: false)
            }
            
            var nameBuf = [CChar](repeating: 0, count: 256)
            var errBuf = [CChar](repeating: 0, count: 512)
            
            var opened = ynx_mtp_open_first_uncached(&nameBuf, Int32(nameBuf.count), &errBuf, Int32(errBuf.count))
            
            // If first open failed while autoCloseConflicts is enabled, also reset user ptpcamerad once and retry
            if opened == nil && autoCloseConflicts {
                USBConflictHelper.terminateConflictingApps(includePTPCameraDaemon: true)
                opened = ynx_mtp_open_first_uncached(&nameBuf, Int32(nameBuf.count), &errBuf, Int32(errBuf.count))
            }
            
            guard let dev = opened else {
                let errMsg = String(cString: errBuf)
                throw SwitchTransferError.mtpError(errMsg.isEmpty ? "DBI MTP cihazına bağlanılamadı." : errMsg)
            }
            
            self.device = dev
            let parsedName = String(cString: nameBuf).trimmingCharacters(in: .whitespacesAndNewlines)
            self.deviceName = parsedName.isEmpty ? "Nintendo Switch" : parsedName
            
            try self.refreshStoragesInternal(dev: dev)
        }
    }
    
    public func scanInventory(knownPatchTitleIds: Set<String>) async throws -> SwitchInventorySnapshot {
        try await runOnQueue {
            let dev = try self.ensureDeviceInternal()
            try self.refreshStoragesInternal(dev: dev)
            
            var warnings: [String] = []
            var games: [String: InstalledSwitchGame] = [:]
            var fallbackNames: [String] = []
            
            if let gamesStore = self.installedGamesStorageId {
                games = self.scanInstalledGamesInternal(
                    dev: dev,
                    storageId: gamesStore,
                    knownPatchTitleIds: knownPatchTitleIds
                )
            } else {
                if let savesStore = self.savesStorageId {
                    fallbackNames = self.scanInstalledGameNamesFromSavesInternal(dev: dev, savesStorageId: savesStore)
                }
                let hasProdKeys = self.hasProdKeysOnSDInternal(dev: dev, sdStorageId: self.sdStorageId)
                if !hasProdKeys {
                    let foundText = fallbackNames.isEmpty ? "" : " (\(fallbackNames.count) oyun '7: Saves' üzerinden listelendi)"
                    warnings.append("SD kartta switch/prod.keys bulunamadı\(foundText). DBI'da tüm oyunlar ve otomatik sürüm doğrulaması için Hekate → Payloads → Lockpick_RCM ile prod.keys oluşturun.")
                } else if fallbackNames.isEmpty {
                    warnings.append("DBI'da '4: Installed games' görünmüyor. Oyun sürüm doğrulaması için Switch'te bir oyuna R basılı tutarak HBMenu → DBI açın.")
                } else {
                    warnings.append("DBI'da '4: Installed games' kapalı: \(fallbackNames.count) oyun '7: Saves' üzerinden bulundu; sürüm kontrolü için DBI'ı R ile Tam RAM'de açın.")
                }
            }
            
            let patches = self.scanInstalledPatchesInternal(dev: dev, sdStorageId: self.sdStorageId)
            
            return SwitchInventorySnapshot(
                mode: .dbiMTP(deviceName: self.deviceName),
                sdFreeBytes: self.sdFreeBytes,
                sdTotalBytes: self.sdTotalBytes,
                nandFreeBytes: self.nandFreeBytes,
                supportsSDGameInstall: self.sdInstallStorageId != nil,
                supportsNANDGameInstall: self.nandInstallStorageId != nil,
                installedGames: games,
                installedGameNamesFallback: fallbackNames,
                installedPatches: patches,
                warnings: warnings
            )
        }
    }
    
    public func installStagedBundle(
        _ bundle: StagedPatchBundle,
        cancellation: TransferCancellationToken,
        progress: @escaping @Sendable (Double, String) -> Void
    ) async throws {
        try await runOnQueue {
            if cancellation.isCancelled { throw SwitchTransferError.cancelled }
            let dev = try self.ensureDeviceInternal()
            try self.refreshStoragesInternal(dev: dev)
            
            guard self.sdStorageId != 0 else {
                throw SwitchTransferError.sdStorageNotFound
            }
            if self.sdFreeBytes > 0 && bundle.totalBytes + (8 * 1024 * 1024) > self.sdFreeBytes {
                throw SwitchTransferError.mtpError("Switch SD kartında yeterli boş alan yok.")
            }
            
            // 1. Clean any previous YamaNX patch files for this TitleID so stale files don't remain
            progress(0.0, "Eski yama kalıntıları kontrol ediliyor...")
            try? self.uninstallPatchInternal(dev: dev, sdStorageId: self.sdStorageId, titleId: bundle.titleId, progress: { _ in })
            
            if cancellation.isCancelled { throw SwitchTransferError.cancelled }
            
            // 2. Folder & directory listing caches for fast hierarchical upload
            var folderIdCache: [String: UInt32] = ["": Self.rootParentId]
            var dirChildrenCache: [UInt32: [String: ynx_mtp_entry_t]] = [:]
            
            func listCachedChildren(parentId: UInt32) throws -> [String: ynx_mtp_entry_t] {
                if let cached = dirChildrenCache[parentId] {
                    return cached
                }
                let entries = try self.listDirInternal(dev: dev, storageId: self.sdStorageId, parentId: parentId)
                var map: [String: ynx_mtp_entry_t] = [:]
                for entry in entries {
                    let name = Self.entryName(entry)
                    map[name.lowercased()] = entry
                }
                dirChildrenCache[parentId] = map
                return map
            }
            
            func ensureFolderPath(_ relDir: String) throws -> UInt32 {
                let parts = relDir.split(separator: "/").map(String.init).filter { !$0.isEmpty }
                var currentKey = ""
                var currentParentId = Self.rootParentId
                
                for part in parts {
                    let nextKey = currentKey.isEmpty ? part.lowercased() : "\(currentKey)/\(part.lowercased())"
                    if let cachedId = folderIdCache[nextKey] {
                        currentParentId = cachedId
                        currentKey = nextKey
                        continue
                    }
                    
                    var children = try listCachedChildren(parentId: currentParentId)
                    if let existing = children[part.lowercased()], existing.is_folder {
                        folderIdCache[nextKey] = existing.item_id
                        currentParentId = existing.item_id
                        currentKey = nextKey
                        continue
                    }
                    
                    // If a file with the same name as the folder somehow exists, remove it first
                    if let conflictFile = children[part.lowercased()], !conflictFile.is_folder {
                        _ = self.deleteObjectInternal(dev: dev, itemId: conflictFile.item_id)
                        children.removeValue(forKey: part.lowercased())
                    }
                    
                    var errBuf = [CChar](repeating: 0, count: 512)
                    let createdId = ynx_mtp_create_folder(dev, self.sdStorageId, currentParentId, part, &errBuf, Int32(errBuf.count))
                    guard createdId != 0 else {
                        let msg = String(cString: errBuf)
                        throw SwitchTransferError.mtpError("Switch üzerinde '\(part)' klasörü oluşturulamadı: \(msg)")
                    }
                    
                    var synthetic = ynx_mtp_entry_t()
                    synthetic.item_id = createdId
                    synthetic.parent_id = currentParentId
                    synthetic.storage_id = self.sdStorageId
                    synthetic.is_folder = true
                    children[part.lowercased()] = synthetic
                    dirChildrenCache[currentParentId] = children
                    
                    folderIdCache[nextKey] = createdId
                    currentParentId = createdId
                    currentKey = nextKey
                }
                return currentParentId
            }
            
            // 3. Upload every staged file (manifest last so incomplete installs aren't marked installed)
            let orderedFiles = bundle.files.sorted { a, b in
                let aIsManifest = a.sdRelativePath.lowercased().hasSuffix("yamanx_manifest.txt")
                let bIsManifest = b.sdRelativePath.lowercased().hasSuffix("yamanx_manifest.txt")
                if aIsManifest != bIsManifest { return !aIsManifest }
                return a.sdRelativePath < b.sdRelativePath
            }
            
            let totalFiles = max(orderedFiles.count, 1)
            let totalBytes = max(bundle.totalBytes, 1)
            var uploadedBytesSoFar: UInt64 = 0
            
            for (idx, file) in orderedFiles.enumerated() {
                if cancellation.isCancelled { throw SwitchTransferError.cancelled }
                
                let comps = file.sdRelativePath.split(separator: "/").map(String.init)
                guard let remoteFileName = comps.last else { continue }
                let parentRelDir = comps.dropLast().joined(separator: "/")
                
                let parentId = try ensureFolderPath(parentRelDir)
                var siblings = try listCachedChildren(parentId: parentId)
                
                // MTP does NOT overwrite existing objects with the same name — delete existing object first
                if let existingObj = siblings[remoteFileName.lowercased()], !existingObj.is_folder {
                    _ = self.deleteObjectInternal(dev: dev, itemId: existingObj.item_id)
                    siblings.removeValue(forKey: remoteFileName.lowercased())
                    dirChildrenCache[parentId] = siblings
                }
                
                let statusLabel = "Switch'e aktarılıyor (\(idx + 1)/\(totalFiles)): \(remoteFileName)"
                let baseFrac = Double(uploadedBytesSoFar) / Double(totalBytes)
                progress(min(baseFrac, 0.99), statusLabel)
                
                final class UploadProgressBox {
                    let cancellation: TransferCancellationToken
                    let baseBytes: UInt64
                    let totalBytes: UInt64
                    let label: String
                    let callback: @Sendable (Double, String) -> Void
                    init(cancellation: TransferCancellationToken, baseBytes: UInt64, totalBytes: UInt64, label: String, callback: @escaping @Sendable (Double, String) -> Void) {
                        self.cancellation = cancellation
                        self.baseBytes = baseBytes
                        self.totalBytes = totalBytes
                        self.label = label
                        self.callback = callback
                    }
                }
                
                let box = UploadProgressBox(
                    cancellation: cancellation,
                    baseBytes: uploadedBytesSoFar,
                    totalBytes: totalBytes,
                    label: statusLabel,
                    callback: progress
                )
                let boxPtr = Unmanaged.passUnretained(box).toOpaque()
                
                let cCallback: ynx_mtp_progress_cb = { sent, _, ctx in
                    guard let ctx else { return 0 }
                    let b = Unmanaged<UploadProgressBox>.fromOpaque(ctx).takeUnretainedValue()
                    if b.cancellation.isCancelled { return 1 }
                    let frac = min(Double(b.baseBytes + sent) / Double(b.totalBytes), 0.99)
                    b.callback(frac, b.label)
                    return 0
                }
                
                var newObjId: UInt32 = 0
                var errBuf = [CChar](repeating: 0, count: 512)
                let rc = ynx_mtp_upload_file(
                    dev,
                    self.sdStorageId,
                    parentId,
                    remoteFileName,
                    file.localURL.path,
                    file.fileSize,
                    cCallback,
                    boxPtr,
                    &newObjId,
                    &errBuf,
                    Int32(errBuf.count)
                )
                
                if cancellation.isCancelled {
                    throw SwitchTransferError.cancelled
                }
                guard rc == 0 else {
                    let msg = String(cString: errBuf)
                    throw SwitchTransferError.mtpError("'\(remoteFileName)' Switch'e gönderilemedi: \(msg)")
                }
                
                var uploadedEntry = ynx_mtp_entry_t()
                uploadedEntry.item_id = newObjId
                uploadedEntry.parent_id = parentId
                uploadedEntry.storage_id = self.sdStorageId
                uploadedEntry.filesize = file.fileSize
                uploadedEntry.is_folder = false
                siblings[remoteFileName.lowercased()] = uploadedEntry
                dirChildrenCache[parentId] = siblings
                
                uploadedBytesSoFar += file.fileSize
            }
            
            progress(1.0, "Kurulum tamamlandı!")
        }
    }
    
    public func uninstallPatch(
        titleId: String,
        progress: @escaping @Sendable (String) -> Void
    ) async throws {
        try await runOnQueue {
            let dev = try self.ensureDeviceInternal()
            try self.refreshStoragesInternal(dev: dev)
            guard self.sdStorageId != 0 else {
                throw SwitchTransferError.sdStorageNotFound
            }
            try self.uninstallPatchInternal(dev: dev, sdStorageId: self.sdStorageId, titleId: titleId, progress: progress)
        }
    }
    
    /// Streams a Switch game/update/DLC package (`.nsp`, `.nsz`, `.xci`, `.xcz`) directly into
    /// DBI's virtual `MicroSD install` (`SD Card install`) or `NAND install` MTP storage.
    public func installGamePackage(
        localURL: URL,
        remoteFileName: String,
        fileSize: UInt64,
        destination: GameInstallDestination,
        cancellation: TransferCancellationToken,
        progress: @escaping @Sendable (_ sentBytes: UInt64, _ totalBytes: UInt64, _ bytesPerSec: Double) -> Void
    ) async throws {
        try await runOnQueue {
            if cancellation.isCancelled { throw SwitchTransferError.cancelled }
            let dev = try self.ensureDeviceInternal()
            try self.refreshStoragesInternal(dev: dev)
            
            let targetStorageId: UInt32
            let availBytes: UInt64
            switch destination {
            case .sdCard:
                guard let id = self.sdInstallStorageId else {
                    throw SwitchTransferError.mtpError("DBI üzerinde 'SD Card install' / 'MicroSD install' sanal deposu bulunamadı. sdmc:/switch/dbi/dbi.config dosyasını kontrol edin.")
                }
                targetStorageId = id
                availBytes = self.sdFreeBytes
            case .nand:
                guard let id = self.nandInstallStorageId else {
                    throw SwitchTransferError.mtpError("DBI üzerinde 'NAND install' sanal deposu bulunamadı.")
                }
                targetStorageId = id
                availBytes = self.nandFreeBytes
            }
            
            if availBytes > 0 && fileSize > availBytes {
                let neededStr = ByteCountFormatter.string(fromByteCount: Int64(fileSize), countStyle: .file)
                let freeStr = ByteCountFormatter.string(fromByteCount: Int64(availBytes), countStyle: .file)
                throw SwitchTransferError.mtpError("Hedef hafızada yeterli boş alan yok (Gereken: \(neededStr), Boş: \(freeStr)).")
            }
            
            final class GameUploadBox {
                let cancellation: TransferCancellationToken
                let totalBytes: UInt64
                let startTime: CFAbsoluteTime
                var lastReportTime: CFAbsoluteTime
                let callback: @Sendable (UInt64, UInt64, Double) -> Void
                
                init(cancellation: TransferCancellationToken, totalBytes: UInt64, callback: @escaping @Sendable (UInt64, UInt64, Double) -> Void) {
                    self.cancellation = cancellation
                    self.totalBytes = max(totalBytes, 1)
                    let now = CFAbsoluteTimeGetCurrent()
                    self.startTime = now
                    self.lastReportTime = 0
                    self.callback = callback
                }
            }
            
            let box = GameUploadBox(cancellation: cancellation, totalBytes: fileSize, callback: progress)
            let boxPtr = Unmanaged.passUnretained(box).toOpaque()
            
            let cCallback: ynx_mtp_progress_cb = { sent, total, ctx in
                guard let ctx else { return 0 }
                let b = Unmanaged<GameUploadBox>.fromOpaque(ctx).takeUnretainedValue()
                if b.cancellation.isCancelled { return 1 }
                let now = CFAbsoluteTimeGetCurrent()
                if now - b.lastReportTime >= 0.08 || sent >= total {
                    b.lastReportTime = now
                    let elapsed = max(now - b.startTime, 0.001)
                    let speed = Double(sent) / elapsed
                    b.callback(sent, max(total, b.totalBytes), speed)
                }
                return 0
            }
            
            var newObjId: UInt32 = 0
            var errBuf = [CChar](repeating: 0, count: 512)
            let rc = ynx_mtp_upload_file(
                dev,
                targetStorageId,
                Self.rootParentId,
                remoteFileName,
                localURL.path,
                fileSize,
                cCallback,
                boxPtr,
                &newObjId,
                &errBuf,
                Int32(errBuf.count)
            )
            
            if cancellation.isCancelled {
                throw SwitchTransferError.cancelled
            }
            guard rc == 0 else {
                let msg = String(cString: errBuf)
                throw SwitchTransferError.mtpError("'\(remoteFileName)' kurulumu sırasında MTP hatası oluştu: \(msg)")
            }
            
            let totalElapsed = max(CFAbsoluteTimeGetCurrent() - box.startTime, 0.001)
            progress(fileSize, fileSize, Double(fileSize) / totalElapsed)
        }
    }
    
    // MARK: - Internal Serial Queue Operations
    
    private func ensureDeviceInternal() throws -> OpaquePointer {
        if let dev = device { return dev }
        var nameBuf = [CChar](repeating: 0, count: 256)
        var errBuf = [CChar](repeating: 0, count: 512)
        guard let reopened = ynx_mtp_open_first_uncached(&nameBuf, Int32(nameBuf.count), &errBuf, Int32(errBuf.count)) else {
            throw SwitchTransferError.deviceNotConnected
        }
        self.device = reopened
        let parsed = String(cString: nameBuf).trimmingCharacters(in: .whitespacesAndNewlines)
        if !parsed.isEmpty { self.deviceName = parsed }
        return reopened
    }
    
    private func refreshStoragesInternal(dev: OpaquePointer) throws {
        var rawStorages = [ynx_mtp_storage_t](repeating: ynx_mtp_storage_t(), count: 16)
        let count = rawStorages.withUnsafeMutableBufferPointer { buf -> Int32 in
            guard let base = buf.baseAddress else { return -1 }
            return ynx_mtp_list_storages(dev, base, Int32(buf.count))
        }
        guard count > 0 else {
            throw SwitchTransferError.mtpError("Switch üzerinde açık MTP deposu bulunamadı. DBI MTP ekranının hazır olduğundan emin olun.")
        }
        
        var foundSD: ynx_mtp_storage_t? = nil
        var foundGames: ynx_mtp_storage_t? = nil
        var foundSaves: ynx_mtp_storage_t? = nil
        var foundSDInstall: ynx_mtp_storage_t? = nil
        var foundNANDInstall: ynx_mtp_storage_t? = nil
        
        for i in 0..<Int(count) {
            let st = rawStorages[i]
            let desc = withUnsafePointer(to: st.description) {
                $0.withMemoryRebound(to: CChar.self, capacity: 256) { String(cString: $0) }
            }
            let lower = desc.lowercased()
            
            if lower.contains("install") {
                if foundSDInstall == nil && (lower.contains("sd") || lower.contains("microsd")) {
                    foundSDInstall = st
                } else if foundNANDInstall == nil && lower.contains("nand") {
                    foundNANDInstall = st
                }
                continue
            }
            
            if foundSD == nil && (lower.contains("sd card") || lower.contains("external sd") || lower.contains("microsd") || lower == "sdmc") {
                foundSD = st
            }
            if foundGames == nil && (lower.contains("installed game") || lower.contains("installed app")) {
                foundGames = st
            }
            if foundSaves == nil && lower.contains("save") {
                foundSaves = st
            }
        }
        
        // Fallback: if user renamed SD storage in custom DBI build, pick the largest non-install capacity storage > 1 GB
        if foundSD == nil {
            for i in 0..<Int(count) {
                let desc = withUnsafePointer(to: rawStorages[i].description) {
                    $0.withMemoryRebound(to: CChar.self, capacity: 256) { String(cString: $0) }
                }.lowercased()
                if !desc.contains("install") && !desc.contains("nand") && rawStorages[i].max_capacity > 1_000_000_000 {
                    foundSD = rawStorages[i]
                    break
                }
            }
        }
        
        guard let sd = foundSD else {
            throw SwitchTransferError.sdStorageNotFound
        }
        
        self.sdStorageId = sd.id
        self.sdFreeBytes = sd.free_space
        self.sdTotalBytes = sd.max_capacity
        self.installedGamesStorageId = foundGames?.id
        self.savesStorageId = foundSaves?.id
        self.sdInstallStorageId = foundSDInstall?.id
        self.nandInstallStorageId = foundNANDInstall?.id
        self.nandFreeBytes = foundNANDInstall?.free_space ?? 0
    }
    
    private func listDirInternal(dev: OpaquePointer, storageId: UInt32, parentId: UInt32) throws -> [ynx_mtp_entry_t] {
        var ptr: UnsafeMutablePointer<ynx_mtp_entry_t>? = nil
        var errBuf = [CChar](repeating: 0, count: 512)
        let count = ynx_mtp_list_dir(dev, storageId, parentId, &ptr, &errBuf, Int32(errBuf.count))
        if count < 0 {
            let msg = String(cString: errBuf)
            throw SwitchTransferError.mtpError(msg.isEmpty ? "MTP dizini okunamadı" : msg)
        }
        guard count > 0, let validPtr = ptr else {
            return []
        }
        defer { ynx_mtp_free_entries(validPtr) }
        return Array(UnsafeBufferPointer(start: validPtr, count: Int(count)))
    }
    
    private static func entryName(_ entry: ynx_mtp_entry_t) -> String {
        withUnsafePointer(to: entry.filename) {
            $0.withMemoryRebound(to: CChar.self, capacity: 512) { String(cString: $0) }
        }
    }
    
    // MARK: - Scanning Installed Games & Versions from DBI "Installed games" (and 7: Saves fallback)
    
    private func hasProdKeysOnSDInternal(dev: OpaquePointer, sdStorageId: UInt32) -> Bool {
        guard sdStorageId != 0,
              let root = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: Self.rootParentId),
              let switchDir = root.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("switch") == .orderedSame }),
              let switchItems = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: switchDir.item_id) else {
            return false
        }
        if switchItems.contains(where: { !$0.is_folder && Self.entryName($0).caseInsensitiveCompare("prod.keys") == .orderedSame }) {
            return true
        }
        if let dbiDir = switchItems.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("DBI") == .orderedSame }),
           let dbiItems = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: dbiDir.item_id),
           dbiItems.contains(where: { !$0.is_folder && Self.entryName($0).caseInsensitiveCompare("prod.keys") == .orderedSame }) {
            return true
        }
        return false
    }
    
    private func scanInstalledGameNamesFromSavesInternal(dev: OpaquePointer, savesStorageId: UInt32) -> [String] {
        guard let rootEntries = try? listDirInternal(dev: dev, storageId: savesStorageId, parentId: Self.rootParentId),
              let installedFolder = rootEntries.first(where: {
                  $0.is_folder && Self.entryName($0).lowercased().contains("installed game")
              }),
              let gameDirs = try? listDirInternal(dev: dev, storageId: savesStorageId, parentId: installedFolder.item_id) else {
            return []
        }
        return gameDirs
            .filter(\.is_folder)
            .map { Self.entryName($0).trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
    }
    
    private func scanInstalledGamesInternal(
        dev: OpaquePointer,
        storageId: UInt32,
        knownPatchTitleIds: Set<String>
    ) -> [String: InstalledSwitchGame] {
        guard let rootEntries = try? listDirInternal(dev: dev, storageId: storageId, parentId: Self.rootParentId) else {
            return [:]
        }
        
        var games: [String: InstalledSwitchGame] = [:]
        var folderByBaseTid: [String: ynx_mtp_entry_t] = [:]
        
        // 1. Primary: Read InstalledApplications.csv if present at root of "Installed games"
        if let csvEntry = rootEntries.first(where: { !($0.is_folder) && Self.entryName($0).lowercased() == "installedapplications.csv" }) {
            let tempCSV = FileManager.default.temporaryDirectory.appendingPathComponent("dbi_installed_\(UUID().uuidString).csv")
            defer { try? FileManager.default.removeItem(at: tempCSV) }
            var errBuf = [CChar](repeating: 0, count: 256)
            if ynx_mtp_download_file(dev, csvEntry.item_id, tempCSV.path, nil, nil, &errBuf, Int32(errBuf.count)) == 0,
               let csvData = try? Data(contentsOf: tempCSV),
               let csvText = String(data: csvData, encoding: .utf8) ?? String(data: csvData, encoding: .isoLatin1) {
                Self.parseInstalledApplicationsCSV(csvText, into: &games)
            }
        }
        
        // 2. Also parse every virtual game folder at root: e.g. "[SD] Game Name [010056E00853A000] [v131072]" or "[1.0.4]"
        for entry in rootEntries where entry.is_folder {
            let folderName = Self.entryName(entry)
            guard let parsed = Self.parseDBIGameFolderName(folderName) else { continue }
            folderByBaseTid[parsed.baseTitleId] = entry
            
            var record = games[parsed.baseTitleId] ?? InstalledSwitchGame(
                titleId: parsed.baseTitleId,
                titleName: parsed.titleName,
                baseVersion: nil,
                updateVersion: nil,
                rawVersionNumber: nil,
                dlcCount: 0,
                storageLocation: parsed.location
            )
            if record.titleName.isEmpty && !parsed.titleName.isEmpty {
                record.titleName = parsed.titleName
            }
            if record.activeDisplayVersion == nil, let folderDispVer = parsed.displayVersion {
                record.updateVersion = folderDispVer
            }
            games[parsed.baseTitleId] = record
        }
        
        // 3. Fallback enrichment: For installed games that HAVE a Turkish patch in yamalar.txt,
        // if activeDisplayVersion is still nil (e.g. CSV only had raw integer version), inspect inside that game folder!
        for (baseTid, game) in games where game.activeDisplayVersion == nil && knownPatchTitleIds.contains(baseTid) {
            guard let folderEntry = folderByBaseTid[baseTid],
                  let innerEntries = try? listDirInternal(dev: dev, storageId: storageId, parentId: folderEntry.item_id) else {
                continue
            }
            var updated = game
            for item in innerEntries where !item.is_folder {
                let fname = Self.entryName(item)
                let lower = fname.lowercased()
                // Format: "[SD] Update | version 786432 [0.12.0.0] | 512 MB" or "Application | version 0 [1.0.0]"
                if let disp = Self.extractDisplayVersionFromDBIInnerEntry(fname) {
                    if lower.contains("update") || lower.contains("patch") {
                        updated.updateVersion = disp
                    } else if lower.contains("application") || lower.contains("base") {
                        if updated.baseVersion == nil { updated.baseVersion = disp }
                    }
                } else if lower.contains("addon") || lower.contains("dlc") {
                    updated.dlcCount += 1
                }
            }
            games[baseTid] = updated
        }
        
        return games
    }
    
    static func parseInstalledApplicationsCSV(_ text: String, into games: inout [String: InstalledSwitchGame]) {
        let cleaned = text.replacingOccurrences(of: "\u{FEFF}", with: "")
        let rawLines = cleaned.components(separatedBy: .newlines).map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }.filter { !$0.isEmpty }
        guard !rawLines.isEmpty else { return }
        
        // Detect delimiter from first line
        let delimiter = detectCSVDelimiter(line: rawLines[0])
        let firstFields = splitCSVLine(rawLines[0], delimiter: delimiter)
        
        var tidCol: Int? = nil
        var nameCol: Int? = nil
        var dispVerCol: Int? = nil
        var rawVerCol: Int? = nil
        var typeCol: Int? = nil
        var locCol: Int? = nil
        var startRow = 0
        
        // Check if row 0 is a header row
        let headerJoined = firstFields.joined(separator: " ").lowercased()
        if headerJoined.contains("title") || headerJoined.contains("version") || headerJoined.contains("name") {
            startRow = 1
            for (idx, rawHeader) in firstFields.enumerated() {
                let h = rawHeader.lowercased().trimmingCharacters(in: .whitespaces)
                if h.contains("title") && h.contains("id") || h == "titleid" || h == "id" {
                    tidCol = idx
                } else if h.contains("display") && h.contains("ver") {
                    dispVerCol = idx
                } else if h == "version" || h == "ver" {
                    rawVerCol = idx
                } else if h.contains("name") || h == "title" {
                    if nameCol == nil { nameCol = idx }
                } else if h.contains("type") || h.contains("kind") {
                    typeCol = idx
                } else if h.contains("storage") || h.contains("location") {
                    locCol = idx
                }
            }
        }
        
        for rowIdx in startRow..<rawLines.count {
            let cols = splitCSVLine(rawLines[rowIdx], delimiter: delimiter)
            if cols.count < 2 { continue }
            
            // Locate 16-hex Title ID
            var rawTid: String? = nil
            if let tc = tidCol, tc < cols.count, let extracted = extractHex16(from: cols[tc]) {
                rawTid = extracted
            } else {
                for c in cols {
                    if let extracted = extractHex16(from: c) {
                        rawTid = extracted
                        break
                    }
                }
            }
            guard let tidHex = rawTid, let tidVal = UInt64(tidHex, radix: 16) else { continue }
            
            let suffix12 = tidVal & 0xFFF
            let suffix13 = tidVal & 0x1FFF
            
            let typeStr = (typeCol != nil && typeCol! < cols.count) ? cols[typeCol!].lowercased() : ""
            let isUpdate = typeStr.contains("update") || typeStr.contains("patch") || (!typeStr.contains("application") && suffix13 == 0x800)
            let isDLC = typeStr.contains("addon") || typeStr.contains("dlc") || (!isUpdate && !typeStr.contains("application") && suffix13 > 0x1000)
            
            // In Horizon OS:
            // - Base Application: T (ends in 000 with bit 12 == 0, except custom homebrew IDs)
            // - Update: T + 0x800 -> T = tidVal & ~0xFFF
            // - DLC (AddOnContent): T + 0x1000 + index -> T = tidVal & ~0x1FFF
            let baseVal: UInt64
            if isDLC {
                baseVal = tidVal & ~0x1FFF
            } else if isUpdate {
                baseVal = tidVal & ~0xFFF
            } else if suffix12 == 0 {
                baseVal = tidVal
            } else {
                baseVal = tidVal
            }
            let baseHex = String(format: "%016llX", baseVal)
            
            let titleName = (nameCol != nil && nameCol! < cols.count) ? cols[nameCol!] : cols[0]
            let loc = (locCol != nil && locCol! < cols.count) ? cols[locCol!] : ""
            
            var dispVer: String? = nil
            if let dc = dispVerCol, dc < cols.count {
                let candidate = cols[dc].trimmingCharacters(in: .whitespaces)
                if isHumanDisplayVersion(candidate) { dispVer = candidate }
            }
            if dispVer == nil {
                // Scan other columns for semantic version like 1.0.4
                for (i, c) in cols.enumerated() where i != nameCol && i != tidCol {
                    let candidate = c.trimmingCharacters(in: .whitespaces)
                    if isHumanDisplayVersion(candidate) {
                        dispVer = candidate
                        break
                    }
                }
            }
            
            var rawVerInt: Int? = nil
            if let rc = rawVerCol, rc < cols.count {
                let digits = cols[rc].trimmingCharacters(in: CharacterSet(charactersIn: "vV "))
                rawVerInt = Int(digits)
            } else if cols.count >= 2 {
                // Standard headerless 3-column DBI CSV: `0xTitleID,rawVersion,"Game Name"`
                let digits = cols[1].trimmingCharacters(in: CharacterSet(charactersIn: "vV "))
                if !digits.isEmpty && digits.allSatisfy(\.isNumber) {
                    rawVerInt = Int(digits)
                }
            }
            
            var entry = games[baseHex] ?? InstalledSwitchGame(
                titleId: baseHex,
                titleName: cleanGameTitle(titleName),
                baseVersion: nil,
                updateVersion: nil,
                rawVersionNumber: nil,
                dlcCount: 0,
                storageLocation: loc
            )
            
            if isDLC {
                entry.dlcCount += 1
            } else if isUpdate {
                if let dv = dispVer { entry.updateVersion = dv }
                if let rv = rawVerInt { entry.rawVersionNumber = max(entry.rawVersionNumber ?? 0, rv) }
            } else {
                let cleanedTitle = cleanGameTitle(titleName)
                if !cleanedTitle.isEmpty { entry.titleName = cleanedTitle }
                if let dv = dispVer { entry.baseVersion = dv }
                if let rv = rawVerInt, entry.rawVersionNumber == nil { entry.rawVersionNumber = rv }
                if !loc.isEmpty { entry.storageLocation = loc }
            }
            
            games[baseHex] = entry
        }
    }
    
    private static func cleanGameTitle(_ s: String) -> String {
        s.replacingOccurrences(of: "[Update]", with: "", options: .caseInsensitive)
         .replacingOccurrences(of: "[UPD]", with: "", options: .caseInsensitive)
         .trimmingCharacters(in: .whitespacesAndNewlines)
    }
    
    private static func isHumanDisplayVersion(_ s: String) -> Bool {
        var t = s.trimmingCharacters(in: .whitespacesAndNewlines)
        if t.hasPrefix("v") || t.hasPrefix("V") { t.removeFirst() }
        guard t.contains(".") else { return false }
        let parts = t.split(separator: ".")
        guard parts.count >= 2 else { return false }
        // Exclude file sizes like "14.4 GB" or "5.6 MB"
        let upper = t.uppercased()
        if upper.contains("GB") || upper.contains("MB") || upper.contains("KB") || upper.contains(" ") {
            return false
        }
        return parts.allSatisfy { !$0.isEmpty && $0.allSatisfy({ $0.isNumber || $0.isLetter }) }
    }
    
    private static func extractHex16(from raw: String) -> String? {
        var s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if s.lowercased().hasPrefix("0x") { s = String(s.dropFirst(2)) }
        if s.count == 16 && s.allSatisfy(\.isHexDigit) {
            return s.uppercased()
        }
        guard let regex = try? NSRegularExpression(pattern: "(?<![0-9A-Fa-f])([0-9A-Fa-f]{16})(?![0-9A-Fa-f])") else {
            return nil
        }
        let ns = s as NSString
        guard let match = regex.firstMatch(in: s, range: NSRange(location: 0, length: ns.length)),
              match.numberOfRanges >= 2 else { return nil }
        return ns.substring(with: match.range(at: 1)).uppercased()
    }
    
    private static func parseDBIGameFolderName(_ folderName: String) -> (baseTitleId: String, titleName: String, location: String, displayVersion: String?)? {
        // Matches e.g.: "[SD] A Hat in Time [010056E00853A000] [1.0.4]" or "A Hat in Time [010056E00853A000] [v262144]"
        guard let bracketRegex = try? NSRegularExpression(pattern: "\\[([^\\]]+)\\]") else { return nil }
        let ns = folderName as NSString
        let matches = bracketRegex.matches(in: folderName, range: NSRange(location: 0, length: ns.length))
        
        var foundTid: String? = nil
        var location = ""
        var dispVer: String? = nil
        
        for m in matches {
            let token = ns.substring(with: m.range(at: 1)).trimmingCharacters(in: .whitespaces)
            if token.count == 16 && token.allSatisfy(\.isHexDigit) {
                foundTid = token.uppercased()
            } else if ["SD", "NAND", "SDMC", "GAMECARD"].contains(token.uppercased()) {
                location = token.uppercased()
            } else if isHumanDisplayVersion(token) {
                dispVer = token
            }
        }
        
        guard let tidHex = foundTid, let tidVal = UInt64(tidHex, radix: 16) else { return nil }
        let baseHex = String(format: "%016llX", tidVal & ~0xFFF)
        
        // Strip bracket segments to get clean title name
        let cleanTitle = bracketRegex
            .stringByReplacingMatches(in: folderName, range: NSRange(location: 0, length: ns.length), withTemplate: "")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        
        return (baseHex, cleanTitle, location, dispVer)
    }
    
    private static func extractDisplayVersionFromDBIInnerEntry(_ fileName: String) -> String? {
        guard let bracketRegex = try? NSRegularExpression(pattern: "\\[([^\\]]+)\\]") else { return nil }
        let ns = fileName as NSString
        let matches = bracketRegex.matches(in: fileName, range: NSRange(location: 0, length: ns.length))
        for m in matches {
            let token = ns.substring(with: m.range(at: 1)).trimmingCharacters(in: .whitespaces)
            if isHumanDisplayVersion(token) {
                return token
            }
        }
        return nil
    }
    
    private static func detectCSVDelimiter(line: String) -> Character {
        var inQuotes = false
        var commas = 0
        var semis = 0
        var tabs = 0
        for ch in line {
            if ch == "\"" { inQuotes.toggle() }
            else if !inQuotes {
                if ch == "," { commas += 1 }
                else if ch == ";" { semis += 1 }
                else if ch == "\t" { tabs += 1 }
            }
        }
        if tabs >= commas && tabs >= semis && tabs > 0 { return "\t" }
        if semis > commas { return ";" }
        return ","
    }
    
    private static func splitCSVLine(_ line: String, delimiter: Character) -> [String] {
        var result: [String] = []
        var current = ""
        var inQuotes = false
        var idx = line.startIndex
        while idx < line.endIndex {
            let ch = line[idx]
            if ch == "\"" {
                let nextIdx = line.index(after: idx)
                if inQuotes && nextIdx < line.endIndex && line[nextIdx] == "\"" {
                    current.append("\"")
                    idx = line.index(after: nextIdx)
                    continue
                }
                inQuotes.toggle()
            } else if ch == delimiter && !inQuotes {
                result.append(current.trimmingCharacters(in: .whitespaces))
                current = ""
            } else {
                current.append(ch)
            }
            idx = line.index(after: idx)
        }
        result.append(current.trimmingCharacters(in: .whitespaces))
        return result
    }
    
    // MARK: - Scanning & Uninstalling SD:/atmosphere/contents Patches
    
    private func scanInstalledPatchesInternal(dev: OpaquePointer, sdStorageId: UInt32) -> [String: PatchInstallState] {
        guard sdStorageId != 0,
              let rootItems = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: Self.rootParentId),
              let atmoDir = rootItems.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("atmosphere") == .orderedSame }),
              let atmoItems = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: atmoDir.item_id),
              let contentsDir = atmoItems.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("contents") == .orderedSame }),
              let titleDirs = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: contentsDir.item_id) else {
            return [:]
        }
        
        var states: [String: PatchInstallState] = [:]
        for dir in titleDirs where dir.is_folder {
            let folderName = Self.entryName(dir)
            guard folderName.count == 16, folderName.allSatisfy(\.isHexDigit) else { continue }
            let tidUpper = folderName.uppercased()
            
            guard let children = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: dir.item_id) else {
                continue
            }
            let hasManifest = children.contains {
                !$0.is_folder && Self.entryName($0).caseInsensitiveCompare("YamaNX_manifest.txt") == .orderedSame
            }
            if hasManifest {
                states[tidUpper] = .installedWithManifest
                continue
            }
            let hasModPayload = children.contains {
                $0.is_folder && ["romfs", "exefs"].contains(Self.entryName($0).lowercased())
            }
            if hasModPayload {
                states[tidUpper] = .installedManual
            }
        }
        return states
    }
    
    private func uninstallPatchInternal(
        dev: OpaquePointer,
        sdStorageId: UInt32,
        titleId: String,
        progress: @escaping @Sendable (String) -> Void
    ) throws {
        let tidUpper = titleId.uppercased()
        
        // Locate atmosphere/contents/<TitleID>
        guard let rootItems = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: Self.rootParentId),
              let atmoDir = rootItems.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("atmosphere") == .orderedSame }),
              let atmoItems = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: atmoDir.item_id),
              let contentsDir = atmoItems.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("contents") == .orderedSame }),
              let titleDirs = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: contentsDir.item_id),
              let targetTitleDir = titleDirs.first(where: { $0.is_folder && Self.entryName($0).uppercased() == tidUpper }) else {
            return
        }
        
        let titleChildren = (try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: targetTitleDir.item_id)) ?? []
        
        if let manifestEntry = titleChildren.first(where: { !$0.is_folder && Self.entryName($0).caseInsensitiveCompare("YamaNX_manifest.txt") == .orderedSame }) {
            progress("Manifest okunuyor ve yama dosyaları kaldırılıyor...")
            let tempManifest = FileManager.default.temporaryDirectory.appendingPathComponent("manifest_\(UUID().uuidString).txt")
            defer { try? FileManager.default.removeItem(at: tempManifest) }
            
            var errBuf = [CChar](repeating: 0, count: 256)
            if ynx_mtp_download_file(dev, manifestEntry.item_id, tempManifest.path, nil, nil, &errBuf, Int32(errBuf.count)) == 0,
               let text = try? String(contentsOf: tempManifest, encoding: .utf8) {
                let relPaths = text
                    .components(separatedBy: .newlines)
                    .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                    .filter { !$0.isEmpty }
                    .map { line -> String in
                        if line.lowercased().hasPrefix("sdmc:/") {
                            return String(line.dropFirst(6))
                        } else if line.hasPrefix("/") {
                            return String(line.dropFirst())
                        }
                        return line
                    }
                
                var parentDirsToPrune = Set<String>()
                for rel in relPaths {
                    self.deleteByRelativePathInternal(dev: dev, storageId: sdStorageId, relPath: rel)
                    var comps = rel.split(separator: "/").map(String.init)
                    while comps.count > 2 {
                        comps.removeLast()
                        parentDirsToPrune.insert(comps.joined(separator: "/"))
                    }
                }
                
                // Delete manifest itself
                _ = deleteObjectInternal(dev: dev, itemId: manifestEntry.item_id)
                // Also remove any stale Atmosphere romfs_metadata.bin cache in <TitleID>
                if let metaEntry = titleChildren.first(where: { !$0.is_folder && Self.entryName($0).caseInsensitiveCompare("romfs_metadata.bin") == .orderedSame }) {
                    _ = deleteObjectInternal(dev: dev, itemId: metaEntry.item_id)
                }
                
                // Prune empty directories deepest-first
                for dirRel in parentDirsToPrune.sorted(by: { $0.count > $1.count }) {
                    self.deleteFolderIfEmptyByPathInternal(dev: dev, storageId: sdStorageId, relPath: dirRel)
                }
                self.deleteFolderIfEmptyByPathInternal(dev: dev, storageId: sdStorageId, relPath: "atmosphere/contents/\(tidUpper)")
                return
            }
        }
        
        // Manual install fallback: recursively remove romfs, exefs, and stale romfs_metadata.bin under atmosphere/contents/<TitleID>
        progress("Manuel yama klasörleri siliniyor...")
        for child in titleChildren {
            let cname = Self.entryName(child).lowercased()
            if child.is_folder && (cname == "romfs" || cname == "exefs") {
                deleteFolderRecursivelyInternal(dev: dev, storageId: sdStorageId, folderId: child.item_id)
            } else if !child.is_folder && cname == "romfs_metadata.bin" {
                _ = deleteObjectInternal(dev: dev, itemId: child.item_id)
            }
        }
        // Also remove atmosphere/exefs_patches/YamaNX_<TitleID> if present
        if let exefsPatchesDir = atmoItems.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("exefs_patches") == .orderedSame }),
           let patchSets = try? listDirInternal(dev: dev, storageId: sdStorageId, parentId: exefsPatchesDir.item_id),
           let ynxSet = patchSets.first(where: { $0.is_folder && Self.entryName($0).caseInsensitiveCompare("YamaNX_\(tidUpper)") == .orderedSame }) {
            deleteFolderRecursivelyInternal(dev: dev, storageId: sdStorageId, folderId: ynxSet.item_id)
        }
        deleteFolderIfEmptyByPathInternal(dev: dev, storageId: sdStorageId, relPath: "atmosphere/contents/\(tidUpper)")
    }
    
    private func resolveEntryByRelativePathInternal(dev: OpaquePointer, storageId: UInt32, relPath: String) -> ynx_mtp_entry_t? {
        let parts = relPath.split(separator: "/").map(String.init).filter { !$0.isEmpty }
        guard !parts.isEmpty else { return nil }
        
        var currentParent = Self.rootParentId
        for (idx, part) in parts.enumerated() {
            guard let items = try? listDirInternal(dev: dev, storageId: storageId, parentId: currentParent),
                  let match = items.first(where: { Self.entryName($0).caseInsensitiveCompare(part) == .orderedSame }) else {
                return nil
            }
            if idx == parts.count - 1 {
                return match
            }
            guard match.is_folder else { return nil }
            currentParent = match.item_id
        }
        return nil
    }
    
    private func deleteByRelativePathInternal(dev: OpaquePointer, storageId: UInt32, relPath: String) {
        if let entry = resolveEntryByRelativePathInternal(dev: dev, storageId: storageId, relPath: relPath), !entry.is_folder {
            _ = deleteObjectInternal(dev: dev, itemId: entry.item_id)
        }
    }
    
    private func deleteFolderIfEmptyByPathInternal(dev: OpaquePointer, storageId: UInt32, relPath: String) {
        guard let entry = resolveEntryByRelativePathInternal(dev: dev, storageId: storageId, relPath: relPath),
              entry.is_folder,
              let children = try? listDirInternal(dev: dev, storageId: storageId, parentId: entry.item_id),
              children.isEmpty else {
            return
        }
        _ = deleteObjectInternal(dev: dev, itemId: entry.item_id)
    }
    
    private func deleteFolderRecursivelyInternal(dev: OpaquePointer, storageId: UInt32, folderId: UInt32) {
        if let children = try? listDirInternal(dev: dev, storageId: storageId, parentId: folderId) {
            for child in children {
                if child.is_folder {
                    deleteFolderRecursivelyInternal(dev: dev, storageId: storageId, folderId: child.item_id)
                } else {
                    _ = deleteObjectInternal(dev: dev, itemId: child.item_id)
                }
            }
        }
        _ = deleteObjectInternal(dev: dev, itemId: folderId)
    }
    
    @discardableResult
    private func deleteObjectInternal(dev: OpaquePointer, itemId: UInt32) -> Bool {
        var errBuf = [CChar](repeating: 0, count: 256)
        return ynx_mtp_delete_object(dev, itemId, &errBuf, Int32(errBuf.count)) == 0
    }
    
    private func runOnQueue<T: Sendable>(_ block: @escaping @Sendable () throws -> T) async throws -> T {
        try await withCheckedThrowingContinuation { continuation in
            queue.async {
                do {
                    let value = try block()
                    continuation.resume(returning: value)
                } catch {
                    continuation.resume(throwing: error)
                }
            }
        }
    }
}
