import Foundation
import Combine
import SwiftUI

public struct AppUpdateInfo: Identifiable, Equatable {
    public let id: String
    public let version: String
    public let notes: String
    public let releaseURL: URL
}

/// Yamanın kurulacağı yer
public enum InstallTarget: String {
    case meloNX, switchCable
}

/// Arka plandaki işe "vazgeç" demek için
final class CancelFlag {
    private let lock = NSLock()
    private var value = false
    var isSet: Bool { lock.lock(); defer { lock.unlock() }; return value }
    func set() { lock.lock(); value = true; lock.unlock() }
}

public final class AppViewModel: ObservableObject {
    @Published public var allPatches: [Patch] = []
    @Published public var isLoading: Bool = false
    @Published public var errorMessage: String? = nil
    
    @Published public var searchQuery: String = ""
    @Published public var sortMode: SortMode = .nameAsc
    @Published public var filter: PatchFilter = .all
    
    @Published public var favorites: Set<String> = []
    @Published public var installedTitleIds: Set<String> = []
    @Published public var updateNotes: [String: [UpdateNote]] = [:]   // Güncelleme notları, en yenisi başta
    
    @Published public var downloadingPatchId: String? = nil
    @Published public var downloadProgress: Double = 0.0
    @Published public var switchStatus: String = ""      // Switch'e gönderirken gösterilen adım
    @Published public var installTarget: InstallTarget = .meloNX
    @Published public var toastMessage: String? = nil
    @Published public var availableUpdate: AppUpdateInfo? = nil
    @Published public var isUpdateModalPresented: Bool = false
    
    private let favoritesKey = "YamaNXFavorites"
    private let installTargetKey = "YamaNXInstallTarget"
    private var switchCancel: CancelFlag?
    private let firebaseDbUrl = "https://yamanx-sertay-default-rtdb.europe-west1.firebasedatabase.app"
    private let turkishLocale = Locale(identifier: "tr_TR")
    private var cancellables = Set<AnyCancellable>()
    private var ratingsCache: [String: [String: Int]] = [:]
    private var profilesCache: [String: (name: String, staff: Bool)] = [:]
    
    public var currentAppVersion: String {
        Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "2.6.0"
    }
    
    public init() {
        loadFavorites()
        installTarget = InstallTarget(rawValue: UserDefaults.standard.string(forKey: installTargetKey) ?? "") ?? .meloNX
        
        MeloNXManager.shared.$isConnected
            .receive(on: DispatchQueue.main)
            .sink { [weak self] _ in
                self?.refreshInstalledStatus()
            }
            .store(in: &cancellables)
        
        fetchPatches()
        fetchCommunityData()
        checkForUpdates()
    }
    
    public var isMeloNXConnected: Bool {
        MeloNXManager.shared.isConnected
    }
    
    // MARK: - Patches Filtering & Sorting
    
    public var filteredPatches: [Patch] {
        var list = allPatches
        
        // 1. Filter
        switch filter {
        case .all:
            break
        case .installed:
            list = list.filter { installedTitleIds.contains($0.titleId) }
        case .favorites:
            list = list.filter { favorites.contains($0.titleId) }
        }
        
        // 2. Search
        let q = normalize(searchQuery)
        if !q.isEmpty {
            list = list.filter { normalize($0.name).contains(q) || $0.titleId.contains(q.uppercased()) }
        }
        
        // 3. Sort
        return sort(patches: list, by: sortMode)
    }
    
    public var featuredPatches: [Patch] {
        allPatches.sorted(by: { $0.originalIndex > $1.originalIndex }).prefix(15).map { $0 }
    }
    
    public func sort(patches: [Patch], by mode: SortMode) -> [Patch] {
        switch mode {
        case .nameAsc:
            return patches.sorted {
                $0.name.compare($1.name, locale: turkishLocale) == .orderedAscending
            }
        case .nameDesc:
            return patches.sorted {
                $0.name.compare($1.name, locale: turkishLocale) == .orderedDescending
            }
        case .newest:
            return patches.sorted { $0.originalIndex > $1.originalIndex }
        case .oldest:
            return patches.sorted { $0.originalIndex < $1.originalIndex }
        case .sizeDesc:
            return patches.sorted {
                let s0 = $0.sizeBytes <= 0 ? -1 : $0.sizeBytes
                let s1 = $1.sizeBytes <= 0 ? -1 : $1.sizeBytes
                if s0 != s1 { return s0 > s1 }
                return $0.name.compare($1.name, locale: turkishLocale) == .orderedAscending
            }
        case .sizeAsc:
            return patches.sorted {
                let s0 = $0.sizeBytes <= 0 ? Int64.max : $0.sizeBytes
                let s1 = $1.sizeBytes <= 0 ? Int64.max : $1.sizeBytes
                if s0 != s1 { return s0 < s1 }
                return $0.name.compare($1.name, locale: turkishLocale) == .orderedAscending
            }
        case .ratingDesc:
            return patches.sorted {
                if $0.ratingAvg != $1.ratingAvg { return $0.ratingAvg > $1.ratingAvg }
                if $0.ratingCount != $1.ratingCount { return $0.ratingCount > $1.ratingCount }
                return $0.name.compare($1.name, locale: turkishLocale) == .orderedAscending
            }
        }
    }

    // MARK: - Community Ratings & Reviews (Read-Only)

    public func fetchCommunityData() {
        let group = DispatchGroup()
        var loadedRatings: [String: [String: Int]]? = nil
        var loadedProfiles: [String: (name: String, staff: Bool)]? = nil

        if let rUrl = URL(string: "\(firebaseDbUrl)/ratings.json") {
            group.enter()
            var req = URLRequest(url: rUrl, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 8)
            req.setValue("YamaNX-iOS", forHTTPHeaderField: "User-Agent")
            URLSession.shared.dataTask(with: req) { data, _, _ in
                defer { group.leave() }
                guard let data = data,
                      let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return }
                var parsed: [String: [String: Int]] = [:]
                for (tid, rawMap) in root {
                    guard let byUser = rawMap as? [String: Any] else { continue }
                    var m: [String: Int] = [:]
                    for (uid, val) in byUser {
                        if let n = val as? Int, (1...5).contains(n) {
                            m[uid] = n
                        } else if let d = val as? Double, (1...5).contains(Int(d)) {
                            m[uid] = Int(d)
                        }
                    }
                    if !m.isEmpty { parsed[tid.uppercased()] = m }
                }
                loadedRatings = parsed
            }.resume()
        }

        if let pUrl = URL(string: "\(firebaseDbUrl)/profiles.json") {
            group.enter()
            var req = URLRequest(url: pUrl, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 8)
            req.setValue("YamaNX-iOS", forHTTPHeaderField: "User-Agent")
            URLSession.shared.dataTask(with: req) { data, _, _ in
                defer { group.leave() }
                guard let data = data,
                      let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return }
                var parsed: [String: (name: String, staff: Bool)] = [:]
                for (uid, rawObj) in root {
                    guard let obj = rawObj as? [String: Any],
                          let name = (obj["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
                          !name.isEmpty else { continue }
                    let staff = (obj["staff"] as? Bool) ?? false
                    parsed[uid] = (name: name, staff: staff)
                }
                loadedProfiles = parsed
            }.resume()
        }

        group.notify(queue: .main) { [weak self] in
            guard let self = self else { return }
            if let r = loadedRatings { self.ratingsCache = r }
            if let p = loadedProfiles { self.profilesCache = p }
            self.applyRatingsToPatches()
        }
    }

    private func fetchUpdateNotes() {
        guard let url = URL(string: "https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/notlar.json") else { return }
        let req = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 8)
        URLSession.shared.dataTask(with: req) { [weak self] data, response, _ in
            // Hiç not yazılmamışsa dosya yoktur
            guard let http = response as? HTTPURLResponse, http.statusCode == 200,
                  let data = data, let parsed = UpdateNote.parse(data) else { return }
            DispatchQueue.main.async { self?.updateNotes = parsed }
        }.resume()
    }

    private func applyRatingsToPatches() {
        guard !allPatches.isEmpty, !ratingsCache.isEmpty else { return }
        var updated = allPatches
        for i in 0..<updated.count {
            if let map = ratingsCache[updated[i].titleId], !map.isEmpty {
                let sum = map.values.reduce(0, +)
                updated[i].ratingCount = map.count
                updated[i].ratingAvg = Double(sum) / Double(map.count)
            } else {
                updated[i].ratingCount = 0
                updated[i].ratingAvg = 0.0
            }
        }
        self.allPatches = updated
    }

    public func loadReviews(for titleId: String, completion: @escaping ([PatchReview]) -> Void) {
        let tid = titleId.uppercased()
        let ratingsSnap = ratingsCache[tid] ?? [:]
        let profilesSnap = profilesCache
        guard let url = URL(string: "\(firebaseDbUrl)/comments/\(tid).json") else {
            completion([])
            return
        }
        var req = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 8)
        req.setValue("YamaNX-iOS", forHTTPHeaderField: "User-Agent")
        URLSession.shared.dataTask(with: req) { data, _, _ in
            var cmts: [String: [String: Any]] = [:]
            if let data = data,
               let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                for (uid, raw) in root {
                    if let obj = raw as? [String: Any],
                       let txt = (obj["text"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
                       !txt.isEmpty {
                        cmts[uid] = obj
                    }
                }
            }

            var uids = Set<String>(cmts.keys)
            uids.formUnion(ratingsSnap.keys)

            var list: [PatchReview] = uids.map { uid in
                let c = cmts[uid]
                let text = (c?["text"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                let stars = ratingsSnap[uid] ?? 0
                let prof = profilesSnap[uid]
                let isStaff = (prof?.staff ?? false)
                let cName = (c?["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
                let name = (cName?.isEmpty == false ? cName : nil) ?? prof?.name ?? "Oyuncu"
                let ts = (c?["ts"] as? Double) ?? Double((c?["ts"] as? Int) ?? 0)
                return PatchReview(id: uid, name: name, text: text, stars: stars, ts: ts, isStaff: isStaff)
            }

            list.sort { a, b in
                if a.isStaff != b.isStaff { return a.isStaff && !b.isStaff }
                let ac = !a.text.isEmpty, bc = !b.text.isEmpty
                if ac != bc { return ac && !bc }
                if a.ts != b.ts { return a.ts > b.ts }
                return a.stars > b.stars
            }

            DispatchQueue.main.async {
                completion(list)
            }
        }.resume()
    }
    
    // MARK: - Network Fetch & Parse
    
    public func fetchPatches() {
        guard let url = URL(string: "https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/yamalar.txt") else { return }
        let hdUrl = URL(string: "https://raw.githubusercontent.com/sertay1/YamaNX/main/docs/hd-covers.json")
        fetchUpdateNotes()
        
        isLoading = true
        errorMessage = nil
        
        let group = DispatchGroup()
        var fetchedText: String? = nil
        var fetchErr: Error? = nil
        var hdMap: [String: String] = [:]
        
        group.enter()
        URLSession.shared.dataTask(with: url) { data, response, error in
            defer { group.leave() }
            if let error = error {
                fetchErr = error
                return
            }
            if let httpResp = response as? HTTPURLResponse, !(200...299).contains(httpResp.statusCode) {
                fetchErr = NSError(domain: "YamaNX", code: httpResp.statusCode, userInfo: [NSLocalizedDescriptionKey: "Sunucu hatası (HTTP \(httpResp.statusCode))"])
                return
            }
            if let data = data, let txt = String(data: data, encoding: .utf8), txt.count > 50 {
                fetchedText = txt
            } else {
                fetchErr = NSError(domain: "YamaNX", code: -2, userInfo: [NSLocalizedDescriptionKey: "Sunucudan boş liste döndü."])
            }
        }.resume()
        
        if let hdUrl = hdUrl {
            group.enter()
            URLSession.shared.dataTask(with: hdUrl) { data, _, _ in
                defer { group.leave() }
                if let data = data,
                   let dict = try? JSONDecoder().decode([String: String].self, from: data) {
                    var normalized: [String: String] = [:]
                    for (k, v) in dict where v.hasPrefix("http") {
                        normalized[k.uppercased()] = v
                    }
                    hdMap = normalized
                }
            }.resume()
        }
        
        group.notify(queue: .main) { [weak self] in
            self?.isLoading = false
            // İnternet yoksa en son indirilen listeyi göster
            if fetchedText == nil, let cached = self?.loadCachedPatchList() {
                self?.parseYamalar(cached, hdCovers: hdMap)
                self?.showToast("Bağlantı yok, kayıtlı liste gösteriliyor.")
                return
            }
            if let error = fetchErr {
                self?.errorMessage = "Yamalar yüklenemedi: \(error.localizedDescription)"
                return
            }
            guard let text = fetchedText else {
                self?.errorMessage = "Sunucudan geçersiz veri alındı."
                return
            }
            self?.savePatchListToCache(text)
            self?.parseYamalar(text, hdCovers: hdMap)
        }
    }
    
    private var patchListCacheURL: URL? {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first?
            .appendingPathComponent("yamalar.txt")
    }
    
    private func savePatchListToCache(_ text: String) {
        guard let url = patchListCacheURL else { return }
        try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? text.write(to: url, atomically: true, encoding: .utf8)
    }
    
    private func loadCachedPatchList() -> String? {
        guard let url = patchListCacheURL else { return nil }
        return try? String(contentsOf: url, encoding: .utf8)
    }
    
    private func parseYamalar(_ data: String, hdCovers: [String: String] = [:]) {
        var list = [Patch]()
        var index = 0
        let lines = data.components(separatedBy: .newlines)
        
        for lineRaw in lines {
            let line = lineRaw.trimmingCharacters(in: .whitespacesAndNewlines)
            if line.isEmpty || line.hasPrefix("#") { continue }
            
            let parts = line.components(separatedBy: "|")
            if parts.count >= 2 {
                let name = parts[0].trimmingCharacters(in: .whitespacesAndNewlines)
                let titleId = parts[1].replacingOccurrences(of: "[^a-zA-Z0-9]", with: "", options: .regularExpression).uppercased()
                if titleId.isEmpty { continue }
                
                var url = ""
                var yapimci = "Bilinmiyor"
                var version = "Belirtilmemiş"
                var size = "Bilinmiyor"
                var description = ""
                var sha256 = ""
                
                if parts.count >= 3 { url = parts[2].trimmingCharacters(in: .whitespacesAndNewlines) }
                
                if parts.count >= 6 {
                    let p3 = parts[3].trimmingCharacters(in: .whitespacesAndNewlines)
                    let p4 = parts[4].trimmingCharacters(in: .whitespacesAndNewlines)
                    let p5 = parts[5].trimmingCharacters(in: .whitespacesAndNewlines)
                    yapimci = p3.isEmpty ? "Bilinmiyor" : p3
                    version = p4.isEmpty ? "Belirtilmemiş" : p4
                    size = p5.isEmpty ? "Bilinmiyor" : p5
                    if parts.count >= 7 {
                        var tail = parts.dropFirst(6).map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                        if let lastRaw = tail.last {
                            let cand = lastRaw.lowercased().hasPrefix("sha256:") ? String(lastRaw.dropFirst(7)).trimmingCharacters(in: .whitespacesAndNewlines) : lastRaw
                            if cand.count == 64 && cand.unicodeScalars.allSatisfy({ ($0.value >= 48 && $0.value <= 57) || ($0.value >= 65 && $0.value <= 70) || ($0.value >= 97 && $0.value <= 102) }) {
                                sha256 = cand.lowercased()
                                tail.removeLast()
                            }
                        }
                        description = tail.joined(separator: "|").trimmingCharacters(in: .whitespacesAndNewlines)
                    }
                } else if parts.count == 5 {
                    let p3 = parts[3].trimmingCharacters(in: .whitespacesAndNewlines)
                    let p4 = parts[4].trimmingCharacters(in: .whitespacesAndNewlines)
                    if isSizeString(p4) {
                        yapimci = p3.isEmpty ? "Bilinmiyor" : p3
                        size = p4
                    } else {
                        yapimci = p3.isEmpty ? "Bilinmiyor" : p3
                        version = p4.isEmpty ? "Belirtilmemiş" : p4
                    }
                } else if parts.count == 4 {
                    let p3 = parts[3].trimmingCharacters(in: .whitespacesAndNewlines)
                    if isSizeString(p3) {
                        size = p3
                    } else {
                        yapimci = p3.isEmpty ? "Bilinmiyor" : p3
                    }
                }
                
                if size == "Bilinmiyor" || size.isEmpty {
                    for p in parts.dropFirst(2).reversed() {
                        let trimmed = p.trimmingCharacters(in: .whitespacesAndNewlines)
                        if isSizeString(trimmed) {
                            size = trimmed
                            if p == yapimci { yapimci = "Bilinmiyor" }
                            break
                        }
                    }
                }
                
                let sizeBytes = parseSizeToBytes(size)
                let patch = Patch(
                    name: name,
                    titleId: titleId,
                    url: url,
                    yapimci: yapimci,
                    patchVersion: version,
                    size: size,
                    description: description,
                    hdCoverUrl: hdCovers[titleId],
                    sha256: sha256,
                    originalIndex: index,
                    sizeBytes: sizeBytes,
                    isFavorited: favorites.contains(titleId),
                    isInstalled: installedTitleIds.contains(titleId)
                )
                list.append(patch)
                index += 1
            }
        }
        
        self.allPatches = list
        applyRatingsToPatches()
        refreshInstalledStatus()
    }
    
    private func isSizeString(_ s: String) -> Bool {
        let up = s.uppercased()
        return up.contains("MB") || up.contains("GB") || up.contains("KB") || up.contains(" B")
    }
    
    private func parseSizeToBytes(_ sizeStr: String) -> Int64 {
        if sizeStr.isEmpty || sizeStr.caseInsensitiveCompare("Bilinmiyor") == .orderedSame { return 0 }
        let s = sizeStr.uppercased().trimmingCharacters(in: .whitespacesAndNewlines).replacingOccurrences(of: ",", with: ".")
        guard isSizeString(s) else { return 0 }
        
        guard let regex = try? NSRegularExpression(pattern: "([0-9]+(?:\\.[0-9]+)?)\\s*([A-Z]+)?"),
              let match = regex.firstMatch(in: s, range: NSRange(location: 0, length: s.utf16.count)) else {
            return 0
        }
        
        guard let numRange = Range(match.range(at: 1), in: s),
              let num = Double(s[numRange]) else { return 0 }
        
        var unit = ""
        if match.numberOfRanges > 2, let unitRange = Range(match.range(at: 2), in: s) {
            unit = String(s[unitRange])
        }
        
        if unit.contains("GB") {
            return Int64(num * 1024.0 * 1024.0 * 1024.0)
        } else if unit.contains("MB") {
            return Int64(num * 1024.0 * 1024.0)
        } else if unit.contains("KB") {
            return Int64(num * 1024.0)
        }
        return Int64(num)
    }
    
    private func normalize(_ text: String) -> String {
        return text
            .replacingOccurrences(of: "İ", with: "i")
            .replacingOccurrences(of: "I", with: "i")
            .replacingOccurrences(of: "ı", with: "i")
            .lowercased(with: turkishLocale)
            .folding(options: [.diacriticInsensitive, .caseInsensitive], locale: Locale(identifier: "en_US_POSIX"))
            .replacingOccurrences(of: "ı", with: "i")
    }
    
    // MARK: - Actions (Install, Uninstall, Favorites)
    
    public func refreshInstalledStatus() {
        let rawInstalled = MeloNXManager.shared.getInstalledTitleIds()
        if !allPatches.isEmpty {
            let knownIds = Set(allPatches.map { $0.titleId })
            self.installedTitleIds = rawInstalled.intersection(knownIds)
        } else {
            self.installedTitleIds = rawInstalled
        }
        var updated = allPatches
        for i in 0..<updated.count {
            updated[i].isInstalled = installedTitleIds.contains(updated[i].titleId)
        }
        self.allPatches = updated
    }
    
    public func toggleFavorite(titleId: String) {
        if favorites.contains(titleId) {
            favorites.remove(titleId)
            showToast("Favorilerden çıkarıldı.")
        } else {
            favorites.insert(titleId)
            showToast("Favorilere eklendi!")
        }
        saveFavorites()
        let isFav = favorites.contains(titleId)
        var updated = allPatches
        for i in 0..<updated.count where updated[i].titleId == titleId {
            updated[i].isFavorited = isFav
        }
        self.allPatches = updated
    }
    
    private func loadFavorites() {
        let saved = UserDefaults.standard.stringArray(forKey: favoritesKey) ?? []
        self.favorites = Set(saved)
    }
    
    private func saveFavorites() {
        UserDefaults.standard.set(Array(favorites), forKey: favoritesKey)
    }
    
    public func install(patch: Patch) {
        if let activeId = downloadingPatchId {
            if activeId == patch.titleId { return }
            showToast("Şu anda başka bir yama kuruluyor, lütfen bekleyin.")
            return
        }
        guard let url = URL(string: patch.url) else {
            showToast("İndirme linki geçersiz.")
            return
        }
        if installTarget == .switchCable {
            installToSwitch(patch: patch, url: url)
            return
        }
        guard isMeloNXConnected else {
            showToast("Lütfen önce Ayarlar'dan MeloNX klasörünü seçin!")
            return
        }
        
        downloadingPatchId = patch.titleId
        downloadProgress = 0.0
        
        MeloNXManager.shared.installPatch(
            titleId: patch.titleId,
            downloadURL: url,
            expectedSizeBytes: patch.sizeBytes,
            expectedSha256: patch.sha256
        ) { [weak self] prog in
            self?.downloadProgress = prog
        } completion: { [weak self] result in
            self?.downloadingPatchId = nil
            self?.downloadProgress = 0.0
            switch result {
            case .success:
                self?.refreshInstalledStatus()
                self?.showToast("\(patch.name) başarıyla MeloNX'e kuruldu!")
            case .failure(let error):
                self?.showToast("Hata: \(error.localizedDescription)")
            }
        }
    }
    
    public func setInstallTarget(_ target: InstallTarget) {
        installTarget = target
        UserDefaults.standard.set(target.rawValue, forKey: installTargetKey)
    }
    
    /// Yamayı indirir ve kabloyla bağlı Switch'e kurar
    private func installToSwitch(patch: Patch, url: URL) {
        let cancel = CancelFlag()
        switchCancel = cancel
        downloadingPatchId = patch.titleId
        downloadProgress = 0.0
        switchStatus = "Sunucuya bağlanılıyor..."
        DispatchQueue.main.async { UIApplication.shared.isIdleTimerDisabled = true }   // Ekran kapanırsa iOS kablo aktarımını durdurur
        
        let report: (Double, String) -> Void = { [weak self] value, text in
            DispatchQueue.main.async {
                guard let self = self, self.switchCancel === cancel else { return }
                self.downloadProgress = value
                if self.switchStatus != text { self.switchStatus = text }
            }
        }
        
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let fm = FileManager.default
            let root = (fm.urls(for: .cachesDirectory, in: .userDomainMask).first ?? fm.temporaryDirectory).appendingPathComponent("indirme")
            let folder = root.appendingPathComponent(patch.titleId)
            for old in (try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: nil)) ?? [] where old.lastPathComponent != patch.titleId {
                try? fm.removeItem(at: old)
            }
            var message = "\(patch.name) Switch'e kuruldu!"
            var keep = false   // Bağlantı sorunlarında inen dosya durur, tekrar denenince yeniden inmez
            do {
                let file = try FastDownload(url: url, folder: folder, cancelled: { cancel.isSet }) { done, total, speed, waiting in
                    let mb = 1048576.0
                    var text = waiting ? "Bağlantı bekleniyor... " : "İndiriliyor... "
                    text += total > 0 ? String(format: "%.1f / %.1f MB", Double(done) / mb, Double(total) / mb) : String(format: "%.1f MB", Double(done) / mb)
                    if speed > 0 && !waiting { text += String(format: " • %.1f MB/sn", speed / mb) }
                    report(total > 0 ? 0.6 * Double(done) / Double(total) : 0, text)
                }.run()
                try SwitchSender.send(titleId: patch.titleId, name: patch.name, file: file, cancelled: { cancel.isSet }) { value, text in
                    report(0.6 + 0.4 * value, text)
                }
            } catch {
                message = cancel.isSet ? "Kurulum iptal edildi." : "Hata: \(error.localizedDescription)"
                keep = !cancel.isSet
                if case CableError.refused(_, let reason) = error, reason == CableClient.reasonInstall { keep = false }
            }
            if !keep { FastDownload.clear(folder) }
            let text = message
            DispatchQueue.main.async {
                UIApplication.shared.isIdleTimerDisabled = false
                guard let self = self else { return }
                self.switchCancel = nil
                self.downloadingPatchId = nil
                self.downloadProgress = 0.0
                self.switchStatus = ""
                self.showToast(text)
            }
        }
    }
    
    public func cancelInstall() {
        if let flag = switchCancel {
            flag.set()
            switchStatus = "İptal ediliyor..."
            return
        }
        MeloNXManager.shared.cancelCurrentInstall()
    }
    
    public func uninstall(patch: Patch) {
        do {
            try MeloNXManager.shared.uninstallPatch(titleId: patch.titleId)
            refreshInstalledStatus()
            showToast("\(patch.name) yaması kaldırıldı.")
        } catch {
            showToast("Kaldırma hatası: \(error.localizedDescription)")
        }
    }
    
    public func showToast(_ msg: String) {
        withAnimation {
            self.toastMessage = msg
        }
        let duration: Double = msg.lowercased().contains("hata") ? 6.0 : 2.2
        DispatchQueue.main.asyncAfter(deadline: .now() + duration) {
            withAnimation {
                if self.toastMessage == msg {
                    self.toastMessage = nil
                }
            }
        }
    }
    
    // MARK: - GitHub Releases Update Check
    
    public func checkForUpdates(manual: Bool = false) {
        guard let url = URL(string: "https://api.github.com/repos/sertay1/YamaNX/releases/latest") else { return }
        
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 10)
        request.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
        request.setValue("YamaNX-iOS", forHTTPHeaderField: "User-Agent")
        
        URLSession.shared.dataTask(with: request) { [weak self] data, response, error in
            guard let self = self,
                  error == nil,
                  let httpResponse = response as? HTTPURLResponse,
                  (200...299).contains(httpResponse.statusCode),
                  let data = data,
                  let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let tagName = json["tag_name"] as? String else {
                if manual {
                    DispatchQueue.main.async {
                        self?.showToast("Güncelleme kontrol edilemedi.")
                    }
                }
                return
            }
            
            let htmlString = (json["html_url"] as? String) ?? "https://github.com/sertay1/YamaNX/releases"
            guard let releaseURL = URL(string: htmlString) else { return }
            let body = (json["body"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            
            let localVersion = self.currentAppVersion
            if self.isRemoteVersion(tagName, newerThan: localVersion) {
                let info = AppUpdateInfo(
                    id: tagName,
                    version: tagName,
                    notes: body,
                    releaseURL: releaseURL
                )
                DispatchQueue.main.async {
                    self.availableUpdate = info
                    self.isUpdateModalPresented = true
                }
            } else if manual {
                DispatchQueue.main.async {
                    self.showToast("Uygulamanız güncel (v\(localVersion)).")
                }
            }
        }.resume()
    }
    
    private func isRemoteVersion(_ remote: String, newerThan local: String) -> Bool {
        func parseComponents(_ str: String) -> [Int] {
            let cleaned = str.trimmingCharacters(in: .whitespacesAndNewlines)
                .replacingOccurrences(of: "^[vV]+", with: "", options: .regularExpression)
            let numericPrefix = cleaned.prefix { $0.isNumber || $0 == "." }
            let parts = numericPrefix.split(separator: ".").compactMap { Int($0) }
            return parts.isEmpty ? [0] : parts
        }
        
        let r = parseComponents(remote)
        let l = parseComponents(local)
        let count = max(r.count, l.count)
        for i in 0..<count {
            let rv = i < r.count ? r[i] : 0
            let lv = i < l.count ? l[i] : 0
            if rv != lv {
                return rv > lv
            }
        }
        return false
    }
}
