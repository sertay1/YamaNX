import Foundation

public enum PatchStagerError: Error, LocalizedError {
    case invalidDownloadURL
    case downloadFailed(String)
    case noMatchingFilesInArchive(String)
    case cancelled
    
    public var errorDescription: String? {
        switch self {
        case .invalidDownloadURL:
            return "Geçersiz yama indirme bağlantısı."
        case .downloadFailed(let msg):
            return "Yama indirilemedi: \(msg)"
        case .noMatchingFilesInArchive(let tid):
            return "İndirilen arşiv içinde bu oyuna (\(tid)) ait uygun romfs / exefs / exefs_patches dosyası bulunamadı."
        case .cancelled:
            return "İşlem iptal edildi."
        }
    }
}

/// Downloads a patch `.zip` at full Mac speed, extracts & normalizes it into Atmosphere's exact
/// `atmosphere/contents/<TitleID>/...` + `atmosphere/exefs_patches/...` layout, and generates
/// `YamaNX_manifest.txt` (`sdmc:/atmosphere/...`) for 100% compatibility with Switch's `YamaNX.nro`.
public enum PatchStager {
    
    private static let rootJunkExtensions: Set<String> = [
        "jpg", "jpeg", "png", "gif", "bmp", "webp",
        "torrent", "url", "bat", "lnk", "nfo", "txt", "md"
    ]
    
    /// Returns a bundled local verified patch `.zip` URL if one is shipped inside `YamaNX.app/Contents/Resources/local_patches/<TitleID>.zip`.
    public static func bundledLocalPatchZipURL(for titleId: String) -> URL? {
        let tid = titleId.uppercased()
        if let resURL = Bundle.main.url(forResource: tid, withExtension: "zip", subdirectory: "local_patches"),
           FileManager.default.fileExists(atPath: resURL.path) {
            return resURL
        }
        let cwdFallback = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
            .appendingPathComponent("Resources/local_patches/\(tid).zip")
        if FileManager.default.fileExists(atPath: cwdFallback.path) {
            return cwdFallback
        }
        return nil
    }
    
    public static func downloadAndStage(
        patch: Patch,
        cancellation: TransferCancellationToken,
        progress: @escaping @Sendable (Double, String) -> Void
    ) async throws -> StagedPatchBundle {
        let localOverrideZip = bundledLocalPatchZipURL(for: patch.titleId)
        guard localOverrideZip != nil || URL(string: patch.url) != nil else {
            throw PatchStagerError.invalidDownloadURL
        }
        if cancellation.isCancelled { throw PatchStagerError.cancelled }
        
        let fm = FileManager.default
        let workDir = fm.temporaryDirectory.appendingPathComponent("YamaNX_Work_\(patch.titleId)_\(UUID().uuidString)")
        let stagingRoot = workDir.appendingPathComponent("sd_stage")
        let tempZipURL = workDir.appendingPathComponent("patch.zip")
        
        try fm.createDirectory(at: stagingRoot, withIntermediateDirectories: true)
        
        do {
            // 1. Use bundled verified ZIP if available, otherwise download from remote URL
            if let localZip = localOverrideZip {
                progress(0.40, "Uygulama içi doğrulanmış v1.5.3 yama paketi kullanılıyor...")
                try fm.copyItem(at: localZip, to: tempZipURL)
                progress(0.75, "Yerel yama paketi hazır.")
            } else if let downloadURL = URL(string: patch.url) {
                progress(0.02, "Yama arşivi indiriliyor (\(patch.size))...")
                try await downloadArchive(
                    from: downloadURL,
                    to: tempZipURL,
                    cancellation: cancellation
                ) { dlFrac in
                    progress(dlFrac * 0.75, "Yama indiriliyor... %\(Int(dlFrac * 100))")
                }
            }
            
            if cancellation.isCancelled { throw PatchStagerError.cancelled }
            
            // 2. Inspect & map entries (75% -> 100% of stage phase)
            progress(0.76, "ZIP arşivi inceleniyor...")
            let entries = try ZipExtractor.listEntries(zipURL: tempZipURL)
            let tidUpper = patch.titleId.uppercased()
            
            var plannedRelativePaths: [String: String] = [:] // entry.path -> sdRelativePath
            let hasTitleIdFolder = entries.contains { entry in
                !entry.isDirectory && entry.components.contains(where: { $0.uppercased() == tidUpper })
            }
            
            for entry in entries where !entry.isDirectory {
                if let rel = mapEntryToSDRelativePath(entry: entry, titleIdUpper: tidUpper, archiveHasTitleIdFolder: hasTitleIdFolder) {
                    plannedRelativePaths[entry.path] = rel
                }
            }
            
            guard !plannedRelativePaths.isEmpty else {
                throw PatchStagerError.noMatchingFilesInArchive(tidUpper)
            }
            
            try ZipExtractor.extract(
                zipURL: tempZipURL,
                entries: entries,
                cancellation: cancellation,
                destinationFor: { entry in
                    guard let sdRel = plannedRelativePaths[entry.path] else { return nil }
                    return stagingRoot.appendingPathComponent(sdRel)
                },
                progressHandler: { extFrac in
                    progress(0.76 + extFrac * 0.22, "Arşiv çıkartılıyor... %\(Int(extFrac * 100))")
                }
            )
            
            // Delete downloaded zip immediately to save disk space
            try? fm.removeItem(at: tempZipURL)
            
            // 3. Collect extracted files & write Switch-compatible YamaNX_manifest.txt
            var stagedFiles: [StagedPatchFile] = []
            var totalBytes: UInt64 = 0
            
            let uniqueRelPaths = Array(Set(plannedRelativePaths.values)).sorted()
            for rel in uniqueRelPaths {
                let localURL = stagingRoot.appendingPathComponent(rel)
                guard fm.fileExists(atPath: localURL.path) else { continue }
                let size = ((try? fm.attributesOfItem(atPath: localURL.path))?[.size] as? NSNumber)?.uint64Value ?? 0
                stagedFiles.append(StagedPatchFile(sdRelativePath: rel, localURL: localURL, fileSize: size))
                totalBytes += size
            }
            
            guard !stagedFiles.isEmpty else {
                throw PatchStagerError.noMatchingFilesInArchive(tidUpper)
            }
            
            let manifestRelPath = "atmosphere/contents/\(tidUpper)/YamaNX_manifest.txt"
            let manifestLocalURL = stagingRoot.appendingPathComponent(manifestRelPath)
            try fm.createDirectory(at: manifestLocalURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            
            let manifestText = stagedFiles.map(\.switchManifestPath).joined(separator: "\n") + "\n"
            let manifestData = Data(manifestText.utf8)
            try manifestData.write(to: manifestLocalURL, options: .atomic)
            
            stagedFiles.append(StagedPatchFile(
                sdRelativePath: manifestRelPath,
                localURL: manifestLocalURL,
                fileSize: UInt64(manifestData.count)
            ))
            totalBytes += UInt64(manifestData.count)
            
            progress(1.0, "Dosyalar Switch aktarımı için hazır.")
            return StagedPatchBundle(
                titleId: tidUpper,
                stagingRootURL: workDir,
                files: stagedFiles,
                totalBytes: totalBytes
            )
        } catch {
            try? fm.removeItem(at: workDir)
            if cancellation.isCancelled {
                throw PatchStagerError.cancelled
            }
            throw error
        }
    }
    
    /// Mirrors `source/main.cpp` `extractZip` path routing, plus safe fallback for bare `romfs/` or `exefs/` archives.
    public static func mapEntryToSDRelativePath(
        entry: ZipEntryInfo,
        titleIdUpper: String,
        archiveHasTitleIdFolder: Bool
    ) -> String? {
        let comps = entry.components
        guard !comps.isEmpty else { return nil }
        if comps.last?.hasPrefix(".") == true { return nil }
        
        // 1. Check `exefs_patches/` anywhere in path (matches source/main.cpp:1320-1344)
        if let epIdx = comps.firstIndex(where: { $0.caseInsensitiveCompare("exefs_patches") == .orderedSame }) {
            let tail = Array(comps[(epIdx + 1)...])
            guard !tail.isEmpty else { return nil }
            if tail.count == 1 {
                // Atmosphere expects <patch_set>/<build_id>.ips under atmosphere/exefs_patches/
                return "atmosphere/exefs_patches/YamaNX_\(titleIdUpper)/\(tail[0])"
            } else {
                return "atmosphere/exefs_patches/\(tail.joined(separator: "/"))"
            }
        }
        
        // 2. Check `<TitleID>/` segment (matches source/main.cpp:1346-1395)
        if let tidIdx = comps.firstIndex(where: { $0.uppercased() == titleIdUpper }) {
            let tail = Array(comps[(tidIdx + 1)...])
            guard !tail.isEmpty else { return nil }
            if tail.count == 1 {
                let ext = URL(fileURLWithPath: tail[0]).pathExtension.lowercased()
                if rootJunkExtensions.contains(ext) || tail[0].caseInsensitiveCompare("YamaNX_manifest.txt") == .orderedSame {
                    return nil
                }
            }
            return "atmosphere/contents/\(titleIdUpper)/\(tail.joined(separator: "/"))"
        }
        
        // 3. Fallback: If archive has no explicit <TitleID> folder, map bare `romfs/` or `exefs/`
        if !archiveHasTitleIdFolder {
            if let payloadIdx = comps.firstIndex(where: {
                let l = $0.lowercased()
                return l == "romfs" || l == "exefs"
            }) {
                let kind = comps[payloadIdx].lowercased()
                let tail = Array(comps[(payloadIdx + 1)...])
                guard !tail.isEmpty else { return nil }
                return "atmosphere/contents/\(titleIdUpper)/\(kind)/\(tail.joined(separator: "/"))"
            }
        }
        
        return nil
    }
    
    public static func downloadArchive(
        from url: URL,
        to destination: URL,
        cancellation: TransferCancellationToken,
        onProgress: @escaping @Sendable (Double) -> Void
    ) async throws {
        final class DownloadDelegate: NSObject, URLSessionDownloadDelegate, @unchecked Sendable {
            let destination: URL
            let cancellation: TransferCancellationToken
            let onProgress: @Sendable (Double) -> Void
            var continuation: CheckedContinuation<Void, Error>?
            var task: URLSessionDownloadTask?
            private var finished = false
            private let lock = NSLock()
            
            init(destination: URL, cancellation: TransferCancellationToken, onProgress: @escaping @Sendable (Double) -> Void) {
                self.destination = destination
                self.cancellation = cancellation
                self.onProgress = onProgress
            }
            
            func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData bytesWritten: Int64, totalBytesWritten: Int64, totalBytesExpectedToWrite: Int64) {
                if cancellation.isCancelled {
                    downloadTask.cancel()
                    finish(with: .failure(PatchStagerError.cancelled))
                    return
                }
                if totalBytesExpectedToWrite > 0 {
                    let frac = min(max(Double(totalBytesWritten) / Double(totalBytesExpectedToWrite), 0.0), 1.0)
                    onProgress(frac)
                }
            }
            
            func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {
                if cancellation.isCancelled {
                    finish(with: .failure(PatchStagerError.cancelled))
                    return
                }
                if let http = downloadTask.response as? HTTPURLResponse, !(200...299).contains(http.statusCode) {
                    finish(with: .failure(PatchStagerError.downloadFailed("HTTP \(http.statusCode)")))
                    return
                }
                do {
                    let fm = FileManager.default
                    if fm.fileExists(atPath: destination.path) {
                        try fm.removeItem(at: destination)
                    }
                    try fm.moveItem(at: location, to: destination)
                    onProgress(1.0)
                    finish(with: .success(()))
                } catch {
                    finish(with: .failure(PatchStagerError.downloadFailed(error.localizedDescription)))
                }
            }
            
            func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
                if let error {
                    if cancellation.isCancelled || (error as NSError).code == NSURLErrorCancelled {
                        finish(with: .failure(PatchStagerError.cancelled))
                    } else {
                        finish(with: .failure(PatchStagerError.downloadFailed(error.localizedDescription)))
                    }
                }
            }
            
            private func finish(with result: Result<Void, Error>) {
                lock.lock()
                guard !finished, let cont = continuation else {
                    lock.unlock()
                    return
                }
                finished = true
                continuation = nil
                lock.unlock()
                cont.resume(with: result)
            }
        }
        
        let config = URLSessionConfiguration.default
        config.timeoutIntervalForRequest = 30
        config.timeoutIntervalForResource = 3600
        
        let delegate = DownloadDelegate(destination: destination, cancellation: cancellation, onProgress: onProgress)
        let session = URLSession(configuration: config, delegate: delegate, delegateQueue: nil)
        defer { session.finishTasksAndInvalidate() }
        
        try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
            delegate.continuation = continuation
            var req = URLRequest(url: url)
            req.setValue("YamaNX-macOS/2.2.0", forHTTPHeaderField: "User-Agent")
            let task = session.downloadTask(with: req)
            delegate.task = task
            task.resume()
        }
    }
}
