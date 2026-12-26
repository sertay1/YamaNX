import Foundation
import CryptoKit

public final class MeloNXManager: NSObject, ObservableObject, URLSessionDownloadDelegate {
    public static let shared = MeloNXManager()
    
    private let bookmarkKey = "MeloNXFolderBookmark"
    private let fallbackPathKey = "MeloNXFolderPath"
    private let linkedTitleIdsKey = "MeloNXLinkedTitleIds"
    private var bgSession: URLSession!
    private var activeDownloadTask: URLSessionDownloadTask?
    private var activeTitleId: String?
    private var activeExpectedSha256: String = ""
    private var activeProgress: ((Double) -> Void)?
    private var activeCompletion: ((Result<Void, Error>) -> Void)?
    private var isCancelled: Bool = false
    
    @Published public var connectedFolderURL: URL?
    @Published public var isConnected: Bool = false
    @Published public var contentsDirectoryURL: URL?
    
    private override init() {
        super.init()
        let config = URLSessionConfiguration.background(withIdentifier: "com.sertay.yamanx.bgdownload")
        config.isDiscretionary = false
        config.sessionSendsLaunchEvents = true
        self.bgSession = URLSession(configuration: config, delegate: self, delegateQueue: nil)
        restoreBookmark()
    }
    
    public func saveBookmark(for url: URL) -> Bool {
        let didStart = url.startAccessingSecurityScopedResource()
        
        var savedBookmark = false
        do {
            let bookmarkData = try url.bookmarkData(
                options: .minimalBookmark,
                includingResourceValuesForKeys: nil,
                relativeTo: nil
            )
            UserDefaults.standard.set(bookmarkData, forKey: bookmarkKey)
            savedBookmark = true
        } catch {
            print("Bookmark kaydetme uyarısı (yedek yol kullanılacak): \(error)")
        }
        
        // Save raw path as fallback (especially helpful inside LiveContainer or local containers)
        UserDefaults.standard.set(url.path, forKey: fallbackPathKey)
        
        // Check accessibility while scope is active
        let contents = resolveContentsURL(from: url, alreadyAccessing: didStart)
        
        if didStart {
            url.stopAccessingSecurityScopedResource()
        }
        
        guard contents != nil || savedBookmark else {
            return false
        }
        
        restoreBookmark()
        return self.isConnected
    }
    
    public func restoreBookmark() {
        var resolvedURL: URL? = nil
        
        if let data = UserDefaults.standard.data(forKey: bookmarkKey) {
            var isStale = false
            do {
                let url = try URL(
                    resolvingBookmarkData: data,
                    options: .withoutUI,
                    relativeTo: nil,
                    bookmarkDataIsStale: &isStale
                )
                resolvedURL = url
                if isStale {
                    let didStart = url.startAccessingSecurityScopedResource()
                    if let newData = try? url.bookmarkData(options: .minimalBookmark, includingResourceValuesForKeys: nil, relativeTo: nil) {
                        UserDefaults.standard.set(newData, forKey: bookmarkKey)
                    }
                    if didStart { url.stopAccessingSecurityScopedResource() }
                }
            } catch {
                print("Bookmark geri yükleme uyarısı: \(error)")
            }
        }
        
        // Fallback to raw path if bookmark resolution failed (e.g. LiveContainer virtualized container)
        if resolvedURL == nil, let rawPath = UserDefaults.standard.string(forKey: fallbackPathKey), !rawPath.isEmpty {
            let candidate = URL(fileURLWithPath: rawPath)
            if FileManager.default.fileExists(atPath: candidate.path) {
                resolvedURL = candidate
            }
        }
        
        guard let validURL = resolvedURL else {
            self.connectedFolderURL = nil
            self.contentsDirectoryURL = nil
            self.isConnected = false
            return
        }
        
        self.connectedFolderURL = validURL
        self.contentsDirectoryURL = resolveContentsURL(from: validURL, alreadyAccessing: false)
        self.isConnected = (self.contentsDirectoryURL != nil)
    }
    
    public func disconnect() {
        UserDefaults.standard.removeObject(forKey: bookmarkKey)
        UserDefaults.standard.removeObject(forKey: fallbackPathKey)
        self.connectedFolderURL = nil
        self.contentsDirectoryURL = nil
        self.isConnected = false
    }
    
    /// Scans accessible local and sibling app containers (such as LiveContainer's shared
    /// `Data/Application/<UUID>/Documents` layout) to locate MeloNX automatically.
    @discardableResult
    public func autoDetectMeloNXFolder() -> Bool {
        let fm = FileManager.default
        let ownHome = URL(fileURLWithPath: NSHomeDirectory()).standardizedFileURL
        let ownDocs = (fm.urls(for: .documentDirectory, in: .userDomainMask).first ?? ownHome.appendingPathComponent("Documents")).standardizedFileURL
        
        var candidates: [URL] = []
        
        // 1. Direct MeloNX subfolder inside current Documents
        candidates.append(ownDocs.appendingPathComponent("MeloNX"))
        
        // 2. Walk up parent directories to inspect sibling containers (LiveContainer / TrollStore)
        var rootsToScan: [URL] = []
        var cursor = ownHome
        for _ in 0..<4 {
            let parent = cursor.deletingLastPathComponent().standardizedFileURL
            if parent.path == cursor.path || parent.path == "/" { break }
            rootsToScan.append(parent)
            cursor = parent
        }
        
        for root in rootsToScan {
            guard let children = try? fm.contentsOfDirectory(atPath: root.path) else { continue }
            for child in children where !child.hasPrefix(".") {
                let childURL = root.appendingPathComponent(child).standardizedFileURL
                if childURL.path == ownHome.path || childURL.path == ownDocs.path { continue }
                
                candidates.append(childURL)
                candidates.append(childURL.appendingPathComponent("Documents"))
                candidates.append(childURL.appendingPathComponent("Documents/MeloNX"))
                candidates.append(childURL.appendingPathComponent("Data/Documents"))
                candidates.append(childURL.appendingPathComponent("Data/Documents/MeloNX"))
            }
        }
        
        for candidate in candidates {
            let std = candidate.standardizedFileURL
            if std.path == ownHome.path || std.path == ownDocs.path { continue }
            if isLikelyMeloNXDirectory(std, fm: fm) {
                if saveBookmark(for: std) {
                    return true
                }
            }
        }
        
        return false
    }
    
    private func isLikelyMeloNXDirectory(_ dir: URL, fm: FileManager) -> Bool {
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: dir.path, isDirectory: &isDir), isDir.boolValue else {
            return false
        }
        if dir.lastPathComponent.lowercased() == "melonx" {
            return true
        }
        let hasBis = fm.fileExists(atPath: dir.appendingPathComponent("bis").path)
        let hasSystem = fm.fileExists(atPath: dir.appendingPathComponent("system").path)
        let hasMods = fm.fileExists(atPath: dir.appendingPathComponent("mods").path)
        let hasModsContents = fm.fileExists(atPath: dir.appendingPathComponent("mods/contents").path)
        let hasConfig = fm.fileExists(atPath: dir.appendingPathComponent("Config.json").path)
            || fm.fileExists(atPath: dir.appendingPathComponent("config.json").path)
        
        if hasBis && hasSystem { return true }
        if hasModsContents && (hasBis || hasSystem || hasConfig) { return true }
        if hasMods && hasConfig { return true }
        return false
    }
    
    private func resolveContentsURL(from rootURL: URL, alreadyAccessing: Bool) -> URL? {
        let didStart = alreadyAccessing ? false : rootURL.startAccessingSecurityScopedResource()
        defer {
            if didStart {
                rootURL.stopAccessingSecurityScopedResource()
            }
        }
        
        let fm = FileManager.default
        let lastComponent = rootURL.lastPathComponent.lowercased()
        
        let target: URL
        if lastComponent == "contents" {
            target = rootURL
        } else if lastComponent == "mods" {
            target = rootURL.appendingPathComponent("contents")
        } else if fm.fileExists(atPath: rootURL.appendingPathComponent("contents").path) && lastComponent != "melonx" {
            // Selected directory directly contains 'contents'
            target = rootURL.appendingPathComponent("contents")
        } else if fm.fileExists(atPath: rootURL.appendingPathComponent("MeloNX/mods").path) {
            // Selected parent directory of MeloNX
            target = rootURL.appendingPathComponent("MeloNX/mods/contents")
        } else {
            // Selected MeloNX root folder (or Documents folder)
            target = rootURL.appendingPathComponent("mods/contents")
        }
        
        if !fm.fileExists(atPath: target.path) {
            do {
                try fm.createDirectory(at: target, withIntermediateDirectories: true)
            } catch {
                print("contents klasörü oluşturulamadı: \(error)")
                return nil
            }
        }
        
        // Verify real write permission (do not report connected on read-only paths)
        let probeURL = target.appendingPathComponent(".yamanx_write_test_\(UUID().uuidString)")
        do {
            try Data("ok".utf8).write(to: probeURL)
            try? fm.removeItem(at: probeURL)
        } catch {
            print("contents klasörü yazma izni doğrulaması başarısız: \(error)")
            return nil
        }
        
        return target
    }
    
    public func getInstalledTitleIds() -> Set<String> {
        guard let contentsURL = contentsDirectoryURL,
              let rootURL = connectedFolderURL else {
            return []
        }
        
        let didStart = rootURL.startAccessingSecurityScopedResource()
        defer { if didStart { rootURL.stopAccessingSecurityScopedResource() } }
        
        let fm = FileManager.default
        guard let items = try? fm.contentsOfDirectory(atPath: contentsURL.path) else {
            return []
        }
        
        var installed = Set<String>()
        let titleIdRegex = try? NSRegularExpression(pattern: "^[0-9A-Fa-f]{16}$")
        
        for item in items {
            let range = NSRange(location: 0, length: item.utf16.count)
            guard titleIdRegex?.firstMatch(in: item, range: range) != nil else { continue }
            
            let subURL = contentsURL.appendingPathComponent(item)
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: subURL.path, isDirectory: &isDir), isDir.boolValue else { continue }
            
            if hasActivePatchFiles(in: subURL, fm: fm) {
                installed.insert(item.uppercased())
            }
        }
        
        return installed
    }
    
    private func hasActivePatchFiles(in titleDir: URL, fm: FileManager) -> Bool {
        // Sadece YamaNX'in kendi Turkce_Yama klasörünü kontrol et (diğer modları yama sanma! #26)
        let modDir = titleDir.appendingPathComponent("Turkce_Yama")
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: modDir.path, isDirectory: &isDir), isDir.boolValue else {
            return false
        }
        return directoryContainsFiles(modDir, fm: fm)
    }
    
    public func cancelCurrentInstall() {
        isCancelled = true
        activeDownloadTask?.cancel()
    }
    
    private func computeFileSHA256(_ url: URL) throws -> String {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        var hasher = SHA256()
        while true {
            let chunk = try handle.read(upToCount: 1 << 20)
            guard let data = chunk, !data.isEmpty else { break }
            hasher.update(data: data)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }
    
    public func installPatch(
        titleId: String,
        downloadURL: URL,
        expectedSizeBytes: Int64 = 0,
        expectedSha256: String = "",
        progress: @escaping (Double) -> Void,
        completion: @escaping (Result<Void, Error>) -> Void
    ) {
        guard contentsDirectoryURL != nil,
              connectedFolderURL != nil else {
            completion(.failure(NSError(domain: "YamaNX", code: -1, userInfo: [NSLocalizedDescriptionKey: "MeloNX klasörü bağlı değil."])))
            return
        }
        
        // Boş alan kontrolü (#54)
        let requiredBytes: Int64 = expectedSizeBytes > 0 ? (expectedSizeBytes * 2 + 32 * 1024 * 1024) : (48 * 1024 * 1024)
        let homeURL = URL(fileURLWithPath: NSHomeDirectory())
        if let vals = try? homeURL.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey]),
           let avail = vals.volumeAvailableCapacityForImportantUsage,
           avail > 0 && avail < requiredBytes {
            let freeMB = avail / (1024 * 1024)
            let needMB = (requiredBytes + 1_048_575) / (1024 * 1024)
            completion(.failure(NSError(
                domain: "YamaNX",
                code: -4,
                userInfo: [NSLocalizedDescriptionKey: "Depolamada yeterli boş alan yok (\(freeMB) MB boş, ~\(needMB) MB gerekli)."]
            )))
            return
        }
        
        isCancelled = false
        activeTitleId = titleId
        activeExpectedSha256 = expectedSha256.lowercased()
        activeProgress = progress
        activeCompletion = completion
        
        let task = bgSession.downloadTask(with: downloadURL)
        activeDownloadTask = task
        task.resume()
    }
    
    // MARK: - URLSessionDownloadDelegate (Background-Safe Download #51)
    
    public func urlSession(
        _ session: URLSession,
        downloadTask: URLSessionDownloadTask,
        didWriteData bytesWritten: Int64,
        totalBytesWritten: Int64,
        totalBytesExpectedToWrite: Int64
    ) {
        guard totalBytesExpectedToWrite > 0 else { return }
        let frac = min(max(Double(totalBytesWritten) / Double(totalBytesExpectedToWrite), 0.0), 1.0)
        DispatchQueue.main.async { [weak self] in
            self?.activeProgress?(frac * 0.75)
        }
    }
    
    public func urlSession(
        _ session: URLSession,
        downloadTask: URLSessionDownloadTask,
        didFinishDownloadingTo location: URL
    ) {
        guard let titleId = activeTitleId,
              let contentsURL = contentsDirectoryURL,
              let rootURL = connectedFolderURL else {
            finishActiveInstall(.failure(NSError(domain: "YamaNX", code: -1, userInfo: [NSLocalizedDescriptionKey: "MeloNX klasörü bağlı değil."])))
            return
        }
        
        if let httpResp = downloadTask.response as? HTTPURLResponse, !(200...299).contains(httpResp.statusCode) {
            finishActiveInstall(.failure(NSError(
                domain: "YamaNX",
                code: httpResp.statusCode,
                userInfo: [NSLocalizedDescriptionKey: "Sunucu indirme hatası (HTTP \(httpResp.statusCode))."]
            )))
            return
        }
        
        let fm = FileManager.default
        let tempZip = fm.temporaryDirectory.appendingPathComponent("\(titleId)_\(UUID().uuidString).zip")
        do {
            if fm.fileExists(atPath: tempZip.path) { try fm.removeItem(at: tempZip) }
            try fm.moveItem(at: location, to: tempZip)
        } catch {
            finishActiveInstall(.failure(error))
            return
        }
        
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else { return }
            defer { try? fm.removeItem(at: tempZip) }
            
            var stageModDirs: [String: URL] = [:]
            var sdStages: [String: (stage: URL, final: URL)] = [:]
            let cleanupStages: () -> Void = {
                for (_, sd) in stageModDirs {
                    try? fm.removeItem(at: sd)
                }
                for (_, sd) in sdStages {
                    try? fm.removeItem(at: sd.stage)
                }
            }
            
            do {
                if self.isCancelled { throw ZipExtractorError.cancelled }
                
                // Opsiyonel SHA-256 doğrulama (#35)
                if !self.activeExpectedSha256.isEmpty {
                    let gotHash = try self.computeFileSHA256(tempZip)
                    if gotHash != self.activeExpectedSha256 {
                        throw NSError(domain: "YamaNX", code: -5, userInfo: [NSLocalizedDescriptionKey: "Dosya bütünlüğü (SHA-256) doğrulanamadı!"])
                    }
                }
                
                let entries = try ZipExtractor.listEntries(zipURL: tempZip)
                guard !entries.isEmpty else { throw ZipExtractorError.invalidZipFile }
                
                let didStart = rootURL.startAccessingSecurityScopedResource()
                defer { if didStart { rootURL.stopAccessingSecurityScopedResource() } }
                
                if !fm.fileExists(atPath: contentsURL.path) {
                    try fm.createDirectory(at: contentsURL, withIntermediateDirectories: true)
                }
                
                // Gerçek açılmış boyuta göre alan kontrolü (indirilen ZIP zaten diskte)
                let unpackedBytes = entries.reduce(Int64(0)) { $0 + ($1.isDirectory ? 0 : Int64(clamping: $1.uncompressedSize)) }
                let neededBytes = unpackedBytes + 32 * 1024 * 1024
                if let vals = try? URL(fileURLWithPath: NSHomeDirectory()).resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey]),
                   let avail = vals.volumeAvailableCapacityForImportantUsage,
                   avail > 0 && avail < neededBytes {
                    throw NSError(domain: "YamaNX", code: -4, userInfo: [NSLocalizedDescriptionKey: "Depolamada yeterli boş alan yok (\(avail / (1024 * 1024)) MB boş, ~\((neededBytes + 1_048_575) / (1024 * 1024)) MB gerekli)."])
                }
                
                let lowerTitleId = titleId.lowercased()
                let hasPayloadDirs = entries.contains { entry in
                    entry.components.contains {
                        let lower = $0.lowercased()
                        return lower == "romfs" || lower == "exefs" || lower == "exefs_patches"
                    }
                }
                let fallbackStripCount = hasPayloadDirs ? 0 : self.computeFallbackStripCount(entries: entries, titleId: titleId)
                
                var discoveredIds = Set<String>()
                for entry in entries where !entry.isDirectory {
                    if let tid = self.extractEntryTitleId(from: entry) {
                        discoveredIds.insert(tid)
                    }
                }
                let singleRemap = (discoveredIds.count == 1 && !discoveredIds.contains(lowerTitleId))
                var allTargetIds = singleRemap ? Set([lowerTitleId]) : discoveredIds
                allTargetIds.insert(lowerTitleId)
                
                var finalModDirs: [String: URL] = [:]
                for tid in allTargetIds {
                    let targetTitleDir = contentsURL.appendingPathComponent(tid)
                    if let existingEntries = try? fm.contentsOfDirectory(atPath: contentsURL.path),
                       let matched = existingEntries.first(where: { $0.caseInsensitiveCompare(tid) == .orderedSame }),
                       matched != tid {
                        let oldURL = contentsURL.appendingPathComponent(matched)
                        let tmpRenameURL = contentsURL.appendingPathComponent("\(tid)_tmp_\(UUID().uuidString)")
                        try? fm.moveItem(at: oldURL, to: tmpRenameURL)
                        try? fm.moveItem(at: tmpRenameURL, to: targetTitleDir)
                    }
                    if !fm.fileExists(atPath: targetTitleDir.path) {
                        try fm.createDirectory(at: targetTitleDir, withIntermediateDirectories: true)
                    }
                    
                    // Elle konmuş romfs/exefs klasörlerini silmek yerine yedekle (#27)
                    for legacyName in ["romfs", "exefs"] {
                        let legacyURL = targetTitleDir.appendingPathComponent(legacyName)
                        if fm.fileExists(atPath: legacyURL.path) {
                            let stamp = Int(Date().timeIntervalSince1970)
                            let backupURL = targetTitleDir.appendingPathComponent("\(legacyName)_YamaNX_Yedek_\(stamp)")
                            try? fm.moveItem(at: legacyURL, to: backupURL)
                        }
                    }
                    
                    // Atomik kurulum: geçici stage klasörüne çıkart (#28)
                    let stageDir = targetTitleDir.appendingPathComponent("Turkce_Yama.__yamanx_tmp__")
                    if fm.fileExists(atPath: stageDir.path) { try? fm.removeItem(at: stageDir) }
                    try fm.createDirectory(at: stageDir, withIntermediateDirectories: true)
                    stageModDirs[tid] = stageDir
                    finalModDirs[tid] = targetTitleDir.appendingPathComponent("Turkce_Yama")
                }
                
                guard let primaryStageDir = stageModDirs[lowerTitleId] else {
                    throw NSError(domain: "YamaNX", code: -3, userInfo: [NSLocalizedDescriptionKey: "Hedef klasör hazırlanamadı."])
                }
                
                // exefs/subsdk eklentili yamalar dosyalarını sanal SD karttan okur:
                // sdcard/atmosphere/contents/<TitleID>/<klasör>
                let loaderIds = self.sdLoaderTitleIds(entries: entries)
                for entry in entries where !entry.isDirectory {
                    guard let sd = self.sdLocation(for: entry, loaderIds: loaderIds), sdStages[sd.folder] == nil else { continue }
                    guard let sdRoot = self.sdCardURL(contentsURL: contentsURL) else {
                        throw NSError(domain: "YamaNX", code: -6, userInfo: [NSLocalizedDescriptionKey: "Bu yama için Ayarlar'dan MeloNX ana klasörünü seçin."])
                    }
                    let finalDir = sdRoot.appendingPathComponent("atmosphere/contents").appendingPathComponent(sd.folder)
                    let stageDir = finalDir.deletingLastPathComponent().appendingPathComponent(finalDir.lastPathComponent + ".__yamanx_tmp__")
                    if fm.fileExists(atPath: stageDir.path) { try? fm.removeItem(at: stageDir) }
                    try fm.createDirectory(at: stageDir, withIntermediateDirectories: true)
                    sdStages[sd.folder] = (stage: stageDir, final: finalDir)
                }
                
                try ZipExtractor.extract(
                    zipURL: tempZip,
                    entries: entries,
                    destinationFor: { entry in
                        if !entry.isDirectory,
                           let sd = self.sdLocation(for: entry, loaderIds: loaderIds),
                           let target = sdStages[sd.folder] {
                            return sd.path.reduce(target.stage) { $0.appendingPathComponent($1) }
                        }
                        let entryTid = self.extractEntryTitleId(from: entry)
                        let resolvedTid = (singleRemap || entryTid == nil) ? lowerTitleId : entryTid!
                        let destStageDir = stageModDirs[resolvedTid] ?? primaryStageDir
                        return self.resolveDestination(
                            for: entry,
                            hasPayloadDirs: hasPayloadDirs,
                            fallbackStripCount: fallbackStripCount,
                            targetModDir: destStageDir
                        )
                    },
                    shouldCancel: { [weak self] in self?.isCancelled ?? true },
                    progressHandler: { [weak self] p in
                        DispatchQueue.main.async {
                            self?.activeProgress?(0.75 + p * 0.25)
                        }
                    }
                )
                
                if self.isCancelled { throw ZipExtractorError.cancelled }
                
                for (_, sd) in sdStages {
                    if fm.fileExists(atPath: sd.final.path) { try fm.removeItem(at: sd.final) }
                    try fm.moveItem(at: sd.stage, to: sd.final)
                }
                
                // Geçici klasörleri doğrula ve atomik yer değiştir (#28)
                var populatedIds: [String] = []
                for (tid, stageDir) in stageModDirs {
                    guard let finalDir = finalModDirs[tid] else { continue }
                    if self.directoryContainsFiles(stageDir, fm: fm) {
                        let oldBackup = finalDir.deletingLastPathComponent().appendingPathComponent("Turkce_Yama.__yamanx_old__")
                        if fm.fileExists(atPath: oldBackup.path) { try? fm.removeItem(at: oldBackup) }
                        let hadOld = fm.fileExists(atPath: finalDir.path)
                        if hadOld {
                            try fm.moveItem(at: finalDir, to: oldBackup)
                        }
                        do {
                            try fm.moveItem(at: stageDir, to: finalDir)
                            if hadOld { try? fm.removeItem(at: oldBackup) }
                            populatedIds.append(tid)
                        } catch {
                            if hadOld && fm.fileExists(atPath: oldBackup.path) {
                                try? fm.moveItem(at: oldBackup, to: finalDir)
                            }
                            throw error
                        }
                    } else {
                        try? fm.removeItem(at: stageDir)
                    }
                }
                
                guard !populatedIds.isEmpty else {
                    throw NSError(
                        domain: "YamaNX",
                        code: -3,
                        userInfo: [NSLocalizedDescriptionKey: "Kurulum doğrulaması başarısız: Yama dosyaları hedef klasöre yazılamadı."]
                    )
                }
                
                let extraIds = populatedIds.filter { $0 != lowerTitleId }
                self.saveLinkedTitleIds(primaryTitleId: titleId, extraTitleIds: extraIds)
                self.saveSdFolders(titleId: titleId, folders: Array(sdStages.keys))
                self.finishActiveInstall(.success(()))
            } catch {
                cleanupStages()
                self.finishActiveInstall(.failure(error))
            }
        }
    }
    
    public func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        guard let error = error else { return }
        if (error as NSError).code == NSURLErrorCancelled {
            finishActiveInstall(.failure(ZipExtractorError.cancelled))
        } else {
            finishActiveInstall(.failure(error))
        }
    }
    
    private func finishActiveInstall(_ result: Result<Void, Error>) {
        DispatchQueue.main.async { [weak self] in
            guard let self = self else { return }
            let cb = self.activeCompletion
            self.activeDownloadTask = nil
            self.activeTitleId = nil
            self.activeExpectedSha256 = ""
            self.activeProgress = nil
            self.activeCompletion = nil
            cb?(result)
        }
    }
    
    private func resolveDestination(
        for entry: ZipEntryInfo,
        hasPayloadDirs: Bool,
        fallbackStripCount: Int,
        targetModDir: URL
    ) -> URL? {
        let comps = entry.components
        guard !comps.isEmpty else { return nil }
        
        if hasPayloadDirs {
            if let idxPatches = comps.firstIndex(where: { $0.lowercased() == "exefs_patches" }) {
                let remaining = comps[(idxPatches + 1)...]
                guard !entry.isDirectory, let fileName = remaining.last, !fileName.hasPrefix(".") else {
                    return nil
                }
                return targetModDir.appendingPathComponent("exefs").appendingPathComponent(fileName)
            }
            guard let idx = comps.firstIndex(where: {
                let lower = $0.lowercased()
                return lower == "romfs" || lower == "exefs"
            }) else {
                return nil
            }
            let kind = comps[idx].lowercased()
            let payloadRoot = targetModDir.appendingPathComponent(kind)
            let remaining = comps[(idx + 1)...]
            if remaining.isEmpty {
                return entry.isDirectory ? payloadRoot : nil
            }
            if kind == "exefs", !entry.isDirectory, let fileName = remaining.last {
                let lowerFile = fileName.lowercased()
                if lowerFile.hasSuffix(".ips") || lowerFile.hasSuffix(".ips32") || lowerFile.hasSuffix(".pchtxt") {
                    return payloadRoot.appendingPathComponent(fileName)
                }
            }
            return remaining.reduce(payloadRoot) { $0.appendingPathComponent($1) }
        } else {
            guard comps.count > fallbackStripCount else { return nil }
            let remaining = comps[fallbackStripCount...]
            return remaining.reduce(targetModDir) { $0.appendingPathComponent($1) }
        }
    }
    
    private func computeFallbackStripCount(entries: [ZipEntryInfo], titleId: String) -> Int {
        let fileComponents = entries.filter { !$0.isDirectory }.map { $0.components }
        guard let first = fileComponents.first, !first.isEmpty else { return 0 }
        
        var strip = 0
        // If all files share a single top-level wrapper folder, strip it
        if first.count > 1, fileComponents.allSatisfy({ $0.count > 1 && $0[0] == first[0] }) {
            strip = 1
            // If the second level is the TitleID wrapper folder, strip that too
            if first.count > 2,
               first[1].caseInsensitiveCompare(titleId) == .orderedSame,
               fileComponents.allSatisfy({ $0.count > 2 && $0[1].caseInsensitiveCompare(titleId) == .orderedSame }) {
                strip = 2
            }
        } else if first.count > 1,
                  first[0].caseInsensitiveCompare(titleId) == .orderedSame,
                  fileComponents.allSatisfy({ $0.count > 1 && $0[0].caseInsensitiveCompare(titleId) == .orderedSame }) {
            strip = 1
        }
        return strip
    }
    
    private func directoryContainsFiles(_ url: URL, fm: FileManager) -> Bool {
        guard let enumerator = fm.enumerator(
            at: url,
            includingPropertiesForKeys: [.isRegularFileKey],
            options: [.skipsHiddenFiles]
        ) else {
            return false
        }
        for case let fileURL as URL in enumerator {
            if let values = try? fileURL.resourceValues(forKeys: [.isRegularFileKey]),
               values.isRegularFile == true {
                return true
            }
        }
        return false
    }
    
    private func isHex16(_ str: String) -> Bool {
        guard str.count == 16 else { return false }
        return str.unicodeScalars.allSatisfy { scalar in
            (scalar.value >= 48 && scalar.value <= 57) ||
            (scalar.value >= 65 && scalar.value <= 70) ||
            (scalar.value >= 97 && scalar.value <= 102)
        }
    }
    
    private func extractEntryTitleId(from entry: ZipEntryInfo) -> String? {
        let comps = entry.components
        let dirComponents = entry.isDirectory ? comps : Array(comps.dropLast())
        for seg in dirComponents {
            let lower = seg.lowercased()
            if lower == "romfs" || lower == "exefs" || lower == "exefs_patches" {
                break
            }
            if isHex16(lower) {
                return lower
            }
        }
        return nil
    }
    
    // MARK: - Sanal SD kart dosyaları
    
    private static let sdFoldersKey = "YamaNXSdFolders"
    
    /// `<MeloNX>/mods/contents` -> `<MeloNX>/sdcard`
    private func sdCardURL(contentsURL: URL) -> URL? {
        let mods = contentsURL.deletingLastPathComponent()
        guard mods.lastPathComponent.lowercased() == "mods" else { return nil }
        return mods.deletingLastPathComponent().appendingPathComponent("sdcard")
    }
    
    /// exefs içinde subsdk eklentisi bulunan Title ID'ler (küçük harf)
    private func sdLoaderTitleIds(entries: [ZipEntryInfo]) -> Set<String> {
        var ids = Set<String>()
        for entry in entries where !entry.isDirectory {
            let comps = entry.components.map { $0.lowercased() }
            guard let idx = comps.firstIndex(of: "exefs"), comps.count > idx + 1, comps[idx + 1].hasPrefix("subsdk"),
                  let tid = extractEntryTitleId(from: entry) else { continue }
            ids.insert(tid)
        }
        return ids
    }
    
    /// `<TitleID>/<klasör>/...` biçimindeki SD kart dosyasının yeri; romfs/exefs dosyaları için nil
    private func sdLocation(for entry: ZipEntryInfo, loaderIds: Set<String>) -> (folder: String, path: [String])? {
        guard !loaderIds.isEmpty else { return nil }
        let comps = entry.components
        let lower = comps.map { $0.lowercased() }
        if lower.contains("romfs") || lower.contains("exefs") || lower.contains("exefs_patches") { return nil }
        guard let idx = lower.firstIndex(where: { isHex16($0) }), comps.count >= idx + 3, loaderIds.contains(lower[idx]) else { return nil }
        return (folder: "\(comps[idx])/\(comps[idx + 1])", path: Array(comps[(idx + 2)...]))
    }
    
    private func saveSdFolders(titleId: String, folders: [String]) {
        var map = (UserDefaults.standard.dictionary(forKey: Self.sdFoldersKey) as? [String: [String]]) ?? [:]
        map[titleId.uppercased()] = folders.isEmpty ? nil : folders
        UserDefaults.standard.set(map, forKey: Self.sdFoldersKey)
    }
    
    private func removeSdFolders(titleId: String, contentsURL: URL, fm: FileManager) throws {
        let map = (UserDefaults.standard.dictionary(forKey: Self.sdFoldersKey) as? [String: [String]]) ?? [:]
        guard let folders = map[titleId.uppercased()], let sdRoot = sdCardURL(contentsURL: contentsURL) else { return }
        for folder in folders {
            let dir = sdRoot.appendingPathComponent("atmosphere/contents").appendingPathComponent(folder)
            if fm.fileExists(atPath: dir.path) { try fm.removeItem(at: dir) }
            let parent = dir.deletingLastPathComponent()
            if let rest = try? fm.contentsOfDirectory(atPath: parent.path), rest.isEmpty { try? fm.removeItem(at: parent) }
        }
        saveSdFolders(titleId: titleId, folders: [])
    }
    
    private func saveLinkedTitleIds(primaryTitleId: String, extraTitleIds: [String]) {
        var map = (UserDefaults.standard.dictionary(forKey: linkedTitleIdsKey) as? [String: [String]]) ?? [:]
        let key = primaryTitleId.uppercased()
        if extraTitleIds.isEmpty {
            map.removeValue(forKey: key)
        } else {
            map[key] = Array(Set(extraTitleIds.map { $0.lowercased() })).sorted()
        }
        UserDefaults.standard.set(map, forKey: linkedTitleIdsKey)
    }
    
    private func popLinkedTitleIds(primaryTitleId: String) -> [String] {
        var map = (UserDefaults.standard.dictionary(forKey: linkedTitleIdsKey) as? [String: [String]]) ?? [:]
        let key = primaryTitleId.uppercased()
        let extras = map.removeValue(forKey: key) ?? []
        UserDefaults.standard.set(map, forKey: linkedTitleIdsKey)
        return extras
    }
    
    public func uninstallPatch(titleId: String) throws {
        guard let contentsURL = contentsDirectoryURL,
              let rootURL = connectedFolderURL else {
            throw NSError(domain: "YamaNX", code: -1, userInfo: [NSLocalizedDescriptionKey: "MeloNX klasörü bağlı değil."])
        }
        
        let didStart = rootURL.startAccessingSecurityScopedResource()
        defer { if didStart { rootURL.stopAccessingSecurityScopedResource() } }
        
        let fm = FileManager.default
        guard let entries = try? fm.contentsOfDirectory(atPath: contentsURL.path) else { return }
        
        try removeSdFolders(titleId: titleId, contentsURL: contentsURL, fm: fm)
        let extraIds = popLinkedTitleIds(primaryTitleId: titleId)
        let targetIds = Set(([titleId] + extraIds).map { $0.lowercased() })
        
        for entry in entries where targetIds.contains(entry.lowercased()) {
            let titleDir = contentsURL.appendingPathComponent(entry)
            let modDir = titleDir.appendingPathComponent("Turkce_Yama")
            
            if fm.fileExists(atPath: modDir.path) {
                try fm.removeItem(at: modDir)
                let remaining = ((try? fm.contentsOfDirectory(atPath: titleDir.path)) ?? [])
                    .filter { !$0.hasPrefix(".") }
                if remaining.isEmpty {
                    try? fm.removeItem(at: titleDir)
                }
            }
            // Başka modlara dokunma: Turkce_Yama yoksa üst klasörü asla silme (#26)!
        }
    }
}
